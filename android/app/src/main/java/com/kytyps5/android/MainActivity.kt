package com.kytyps5.android

import android.app.Activity
import android.app.AlertDialog
import android.content.ActivityNotFoundException
import android.content.Intent
import android.content.res.ColorStateList
import android.graphics.Color
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Environment
import android.os.Handler
import android.os.Looper
import android.provider.DocumentsContract
import android.provider.Settings
import android.util.Log
import android.view.Gravity
import android.view.View
import android.view.WindowInsets
import android.widget.Button
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.ProgressBar
import android.widget.ScrollView
import android.widget.LinearLayout
import android.widget.TextView
import com.kytyps5.android.hud.HudMode
import com.kytyps5.android.input.OverlayProfileStore
import com.kytyps5.android.library.CoverLoader
import com.kytyps5.android.library.LibraryView
import com.kytyps5.android.library.GameSettingsDialog
import com.kytyps5.android.library.DemonsSoulsDemoFlow
import com.kytyps5.android.library.DemonsSoulsNexusFlow
import com.kytyps5.android.library.DemonsSoulsGeometryFlow
import com.kytyps5.android.library.DemonsSoulsDisplayMode
import com.kytyps5.android.library.DemonsSoulsFogFlow
import com.kytyps5.android.library.DemonsSoulsFirstBootPatch
import com.kytyps5.android.library.DemonsSoulsSpawnRecovery
import com.kytyps5.android.debug.DebugLevel
import com.kytyps5.android.debug.DebugSession
import com.kytyps5.android.debug.ReportProvider
import com.kytyps5.android.debug.SessionSummary
import com.kytyps5.android.pkg.PkgError
import com.kytyps5.android.pkg.PkgInstallException
import com.kytyps5.android.pkg.PkgInstallService
import com.kytyps5.android.pkg.PkgInstaller
import com.kytyps5.android.pkg.PkgKind
import com.kytyps5.android.pkg.PkgState
import com.kytyps5.android.presets.GamePresets
import java.io.File
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors

/** Game picker: checks all-files access, picks and scans the games folder, launches [GameActivity]. */
class MainActivity : Activity() {

    override fun attachBaseContext(newBase: android.content.Context) {
        super.attachBaseContext(LauncherLocale.wrap(newBase))
    }

    private var page = PAGE_LIBRARY
    private var settingsTab = 0

    override fun onSaveInstanceState(outState: Bundle) {
        outState.putInt("launcher_page", page)
        outState.putInt("launcher_settings_tab", settingsTab)
        super.onSaveInstanceState(outState)
    }

    private lateinit var settings: LauncherSettings
    private lateinit var drivers: GpuDriverPanel
    private val worker: ExecutorService = Executors.newSingleThreadExecutor()
    private val mainHandler = Handler(Looper.getMainLooper())
    private var scanRequest = 0
    private var storageDialog: AlertDialog? = null

    private val ui by lazy { YasminUi(this) }
    private lateinit var storageStatus: TextView
    private lateinit var grantButton: Button
    private lateinit var emptyGrantButton: Button
    private lateinit var folderPath: TextView
    private lateinit var scanStatus: TextView
    /** Short messages at the bottom of every page. */
    private lateinit var notice: TextView
    private val hideNotice = Runnable { notice.visibility = View.GONE }
    private lateinit var installPanel: View
    private lateinit var installTitle: TextView
    private lateinit var installText: TextView
    private lateinit var installBar: ProgressBar
    private lateinit var covers: CoverLoader
    private lateinit var library: LibraryView
    private lateinit var gameSettings: GameSettingsDialog
    private var pkgButton: Button? = null
    /** Title ID or path that `tools/yasmin-adb.sh run` asked for; started once the scan finds it. */
    private var adbGame: String? = null

    private val Int.dp: Int get() = (this * resources.displayMetrics.density).toInt()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        page = savedInstanceState?.getInt("launcher_page", PAGE_LIBRARY)?.coerceIn(PAGE_LIBRARY, PAGE_CONTROLS) ?: PAGE_LIBRARY
        settingsTab = savedInstanceState?.getInt("launcher_settings_tab", 0)?.coerceIn(0, 3) ?: 0
        settings = LauncherSettings(this)
        drivers = GpuDriverPanel(
            activity = this,
            settings = settings,
            worker = worker,
            post = { mainHandler.post(it) },
            showMessage = ::showMessage,
        )
        covers = CoverLoader(targetPx = COVER_DP.dp)
        gameSettings = GameSettingsDialog(
            activity = this,
            settings = settings,
            layouts = OverlayProfileStore(File(filesDir, OverlayProfileStore.DIRECTORY_NAME)),
            presets = GamePresets(this, settings),
            driverLabel = { drivers.gameButtonText(it.path) },
            chooseDriver = { game, done -> drivers.chooseForGame(game) { done(); library.refreshDriver() } },
            onSaved = { library.refreshDriver() },
        )
        adbGame = intent?.takeIf { savedInstanceState == null && it.component?.className == ADB_LAUNCH }
            ?.getStringExtra("game")
        setContentView(buildUi())
        applyDefaultGpuDriver()
        window.decorView.post { requestInitialStorageAccess() }
    }

    private fun requestInitialStorageAccess() {
        if (isFinishing || isDestroyed || settings.storageAccessPromptShown) return
        // Record the first opening even if access was already granted externally.
        settings.storageAccessPromptShown = true
        if (Environment.isExternalStorageManager()) return
        storageDialog = AlertDialog.Builder(this)
            .setTitle(this@MainActivity.tr("Acesso aos arquivos"))
            .setMessage(this@MainActivity.tr("Permita o acesso a todos os arquivos para localizar e abrir seus jogos. Na próxima tela, ative a permissão para YasminS5."))
            .setPositiveButton(this@MainActivity.tr("Permitir")) { _, _ -> openAllFilesAccessSettings() }
            .setNegativeButton(this@MainActivity.tr("Agora não"), null)
            .open()
    }

    /** Installs the bundled Turnip on Adreno 8xx on first run (off the main thread: EGL probe + unzip). */
    private fun applyDefaultGpuDriver() {
        val setup = DefaultGpuDriverSetup(this, settings, drivers.store)
        worker.execute {
            val changed = setup.apply()
            mainHandler.post {
                drivers.refresh()
                library.refreshDriver()
                if (changed != null) showMessage(changed)
            }
        }
    }

    override fun onResume() {
        super.onResume()
        refreshStorageState()
        PkgInstallService.listener = ::renderPkgState
        renderPkgState(PkgInstallService.state)
        if (DebugSession.takePendingExport(this)) saveDebugReport()
        ShaderPreparation.takeResult(this)?.let { result ->
            AlertDialog.Builder(this).setTitle(tr("Prepare shaders")).setMessage(result)
                .setPositiveButton("OK", null).open()
        }
        if (Environment.isExternalStorageManager()) {
            ensureDefaultGamesFolder()
            scanGames(settings.gamesRoot)
        } else {
            showMessage(this@MainActivity.tr("Grant all-files access to scan for games."))
        }
    }

    override fun onPause() {
        PkgInstallService.listener = null
        super.onPause()
    }

    override fun onDestroy() {
        storageDialog?.dismiss()
        storageDialog = null
        mainHandler.removeCallbacks(hideNotice)
        worker.shutdownNow()
        covers.shutdown()
        super.onDestroy()
    }


    /** A rail with the pages on the left, as in Yasmin-S4; the app always runs in landscape. */
    private fun buildUi(): View {
        window.statusBarColor = Palette.RAIL
        window.navigationBarColor = Palette.CANVAS
        val pages = listOf(
            tr("▦ Biblioteca") to buildLibraryPage(),
            tr("⚙ Configurações") to buildSettingsPage(),
            tr("GPU / Turnip") to buildDriversPage(),
            tr("Controles") to buildControlsPage(),
        )
        val narrow = resources.configuration.screenWidthDp < 760
        val navigation = pages.map { (title, _) ->
            ui.button(title, YasminUi.Kind.TEXT) {}.apply {
                gravity = Gravity.CENTER_VERTICAL or Gravity.START
                minHeight = 46.dp
                minimumHeight = 46.dp
                setPadding(14.dp, 0, 14.dp, 0)
                isSingleLine = true
                ellipsize = android.text.TextUtils.TruncateAt.END
            }
        }
        fun open(index: Int) {
            page = index
            pages.forEachIndexed { position, (_, view) ->
                view.visibility = if (position == index) View.VISIBLE else View.GONE
            }
            navigation.forEachIndexed { position, button ->
                val on = position == index
                ui.surface(button, if (on) Palette.RAISED else Color.TRANSPARENT)
                button.setTextColor(if (on) Palette.PRIMARY else Palette.SECONDARY)
                button.isSelected = on
            }
        }
        navigation.forEachIndexed { index, button -> button.setOnClickListener { open(index) } }

        val installed = NativeLibrary.isInstalled(this)
        val menu = ui.column(gapDp = 4).apply {
            setPadding(10.dp, 10.dp, 10.dp, 10.dp)
            addView(LinearLayout(context).apply {
                gravity = Gravity.CENTER_VERTICAL
                setPadding(6.dp, 4.dp, 0, 6.dp)
                val flower = if (narrow) 26.dp else 34.dp
                addView(ImageView(context).apply { setImageResource(R.drawable.ic_logo) },
                    LinearLayout.LayoutParams(flower, flower).apply { marginEnd = 8.dp })
                addView(ui.heading("YasminS5", if (narrow) 19f else 22f).apply { isSingleLine = true })
            })
            navigation.forEach { ui.add(this, it) }
            addView(View(context), LinearLayout.LayoutParams(-1, 0, 1f))
            ui.add(this, ui.dim(
                (if (installed) tr("● Core ativo") else tr("Core ausente: %1\$s", NativeLibrary.FILE_NAME)) +
                    "\n" + packageManager.getPackageInfo(packageName, 0).versionName,
                if (installed) Palette.SECONDARY else Palette.DANGER,
            ).apply { setPadding(6.dp, 0, 0, 0) })
        }
        val rail = ScrollView(this).apply {
            setBackgroundColor(Palette.RAIL)
            isFillViewport = true
            isVerticalScrollBarEnabled = false
            addView(menu)
        }
        val content = FrameLayout(this).apply {
            pages.forEach { (_, view) -> addView(view, FrameLayout.LayoutParams(-1, -1)) }
        }
        notice = ui.text("", color = Palette.ON_ACCENT).apply {
            background = ui.rounded(Palette.PRIMARY, YasminUi.CONTROL_RADIUS)
            setPadding(18.dp, 12.dp, 18.dp, 12.dp)
            maxLines = 4
            ellipsize = android.text.TextUtils.TruncateAt.END
            visibility = View.GONE
            accessibilityLiveRegion = View.ACCESSIBILITY_LIVE_REGION_POLITE
            elevation = 6.dp.toFloat()
            setOnClickListener { hideNotice.run() }
            isFocusable = false
        }
        content.addView(notice, FrameLayout.LayoutParams(-2, -2, Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL).apply {
            setMargins(20.dp, 0, 20.dp, 20.dp)
        })
        open(page)

        return FrameLayout(this).apply {
            setBackgroundColor(Palette.CANVAS)
            addView(LinearLayout(context).apply {
                addView(rail, LinearLayout.LayoutParams(-2, -1))
                addView(content, LinearLayout.LayoutParams(0, -1, 1f))
            }, FrameLayout.LayoutParams(-1, -1))
            val railWidth = if (narrow) 148.dp else 190.dp
            rail.layoutParams.width = railWidth
            // Android 15 enforces edge-to-edge; the rail colour runs under the bars, its content does not.
            setOnApplyWindowInsetsListener { view, insets ->
                val bars = insets.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
                rail.setPadding(bars.left, bars.top, 0, bars.bottom)
                rail.layoutParams = rail.layoutParams.apply { width = railWidth + bars.left }
                content.setPadding(0, bars.top, bars.right, bars.bottom)
                view.setPadding(0, 0, 0, 0)
                insets
            }
        }
    }

    private fun buildLibraryPage(): View {
        scanStatus = ui.dim(tr("Verificando jogos..."))
        installTitle = ui.heading("", 19f)
        installText = ui.dim("")
        installBar = ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal).apply {
            max = 100
            progressTintList = ColorStateList.valueOf(Palette.ACCENT)
            indeterminateTintList = ColorStateList.valueOf(Palette.ACCENT)
            progressBackgroundTintList = ColorStateList.valueOf(Palette.LINE)
        }
        installPanel = ui.panel(null,
            LinearLayout(this).apply {
                gravity = Gravity.CENTER_VERTICAL
                addView(installTitle, LinearLayout.LayoutParams(0, -2, 1f).apply { marginEnd = 12.dp })
                addView(ui.button(tr("Cancelar")) { pickPs5Pkg() })
            }, installBar, installText).apply { visibility = View.GONE }
        emptyGrantButton = ui.button(tr("Permitir acesso aos arquivos"), YasminUi.Kind.PRIMARY) { openAllFilesAccessSettings() }
        val empty = ui.column(
            ui.heading(tr("Nenhum jogo encontrado. Escolha a pasta do jogo."), 22f),
            ui.flow(
                emptyGrantButton,
                ui.button(tr("+ Pasta"), YasminUi.Kind.PRIMARY) { openFolderPicker() },
                ui.button(tr("Instalar PKG")) { pickPs5Pkg() },
                ui.button(tr("↻ Atualizar"), YasminUi.Kind.TEXT) { onScanRequested() },
            ), gapDp = 14).apply { setPadding(0, 20.dp, 0, 20.dp) }
        library = LibraryView(this, ui, covers,
            driverText = { drivers.gameButtonText(it.path) },
            onPlay = { launch(it) },
            onSettings = { gameSettings.show(it) },
            onDriver = { drivers.chooseForGame(it) { library.refreshDriver() } },
            onPrepareShaders = ::confirmPrepareShaders,
            onSelected = { settings.lastGame = it.path },
            top = installPanel,
            header = ui.header(tr("Meus jogos"),
                ui.button(tr("+ Pasta")) { openFolderPicker() },
                ui.button(tr("Instalar PKG")) { pickPs5Pkg() },
                ui.button(tr("↻ Atualizar"), YasminUi.Kind.TEXT) { onScanRequested() },
            ),
            status = scanStatus,
            empty = empty,
        )
        return library.view
    }

    private fun scrolling(vararg views: View): View = ScrollView(this).apply {
        isVerticalScrollBarEnabled = false
        clipToPadding = false
        setPadding(16.dp, 14.dp, 16.dp, 14.dp)
        addView(ui.column(*views, gapDp = 12))
    }

    private fun buildSettingsPage(): View {
        storageStatus = ui.dim("")
        grantButton = ui.button(tr("Permitir acesso aos arquivos"), YasminUi.Kind.PRIMARY) { openAllFilesAccessSettings() }
        folderPath = ui.text(settings.gamesRoot).apply {
            maxLines = 2
            ellipsize = android.text.TextUtils.TruncateAt.MIDDLE
        }
        val general = ui.column(
            ui.panel(null, ui.settingRow(tr("Launcher language"), tr("Choose the language used in the launcher and game menus."),
                ui.picker(LauncherLocale.choices.map { LauncherLocale.label(this, it) },
                    LauncherLocale.choices.indexOfFirst { it.tag == LauncherLocale.current(this) }.coerceAtLeast(0),
                    tr("Launcher language")) { selectLauncherLanguage(LauncherLocale.choices[it].tag) }),
                ui.settingRow(tr("Console language"), tr("The language games start in. A game with its own language setting may keep that one."),
                    ui.picker(listOf(tr("Same as the launcher")) + ConsoleLanguage.tags.map(ConsoleLanguage::label),
                        ConsoleLanguage.tags.indexOf(settings.consoleLanguage) + 1, tr("Console language")) {
                        settings.consoleLanguage = ConsoleLanguage.tags.getOrNull(it - 1)
                    })),
            ui.panel(tr("BIBLIOTECA E ARMAZENAMENTO"),
                ui.column(ui.text(tr("Pasta atual:"), bold = true), folderPath, storageStatus, gapDp = 2),
                ui.flow(
                    grantButton,
                    ui.button(tr("Escolher pasta")) { openFolderPicker() },
                    ui.button(tr("Exportar diagnósticos")) { openLogExport() },
                )),
            gapDp = 12)
        val video = ui.column(
            ui.panel(tr("Resolução de saída"),
                ui.segments(Resolution.entries.map { it to tr(it.label) }, settings.resolution) { settings.resolution = it },
                ui.dim(tr("Few games use this value: the picture always fills your screen. Sharpness comes from the internal resolution below."))),
            ui.panel(tr("Resolução interna (Vulkan)"),
                ui.segments(RenderScale.entries.map { it to tr(it.label) }, settings.renderScale) { settings.renderScale = it },
                ui.dim(tr("Referência: 1080p nativo. Em jogos com outra resolução interna, os valores são proporcionais. A saída não muda."))),
            ui.panel(tr("Sombras: acompanhar escala interna (experimental)"),
                ui.segments(ShadowScale.entries.map { it to tr(it.label) }, settings.shadowScale) { settings.shadowScale = it }),
            presentationPanel("APRESENTAÇÃO", "Ampliação e efeitos da imagem final.", PresentationOptions.Group.GRAPHICS),
            presentationPanel("PÓS-PROCESSAMENTO", "Padrões globais; cada jogo pode substituí-los.", PresentationOptions.Group.POST),
            gapDp = 12)
        val performance = ui.column(
            ui.panel(null, ui.switchLine(tr(GameSettingsDialog.GPU_TURBO_LABEL), settings.gpuTurbo) { settings.gpuTurbo = it }.view),
            presentationPanel("DESEMPENHO", "Padrões globais de renderização e apresentação.", PresentationOptions.Group.PERFORMANCE),
            gapDp = 12)
        val sections = listOf(tr("Geral") to general, tr("Vídeo") to video,
            tr("DESEMPENHO") to performance, tr("DEBUG") to buildDebugPanel())
        fun open(index: Int) {
            settingsTab = index
            sections.forEachIndexed { position, (_, view) ->
                view.visibility = if (position == index) View.VISIBLE else View.GONE
            }
        }
        open(settingsTab)
        return scrolling(
            ui.header(tr("⚙ Configurações")),
            ui.sectionTabs(sections.map { it.first }, settingsTab, ::open),
            *sections.map { it.second }.toTypedArray(),
            ui.dim(tr("A engrenagem da capa permite substituir cada opção global.")),
        )
    }

    private fun buildDebugPanel(): View {
        val config = DebugSession.config(this)
        return ui.column(
            ui.dim(tr("Records logs from the next game start. Files: %1\$s", DebugSession.folder(this).path)),
            ui.radioRows(DebugLevel.entries.map { Triple(it, tr(it.label), tr(it.description)) }, config.level) {
                DebugSession.setLevel(this, it)
            },
            ui.panel(null, ui.switchLine(tr("Also save the game's shaders (large)"), config.dumpShaders) {
                DebugSession.setDumpShaders(this, it)
            }.view),
            ui.panel(tr("Test settings"),
                ui.dim(tr("Only when asked to while debugging, for example skip=2b3be82b. Used from the next game start with debugging on.")),
                ui.input(DebugSession.testSettings(this), tr("Test settings")) { DebugSession.setTestSettings(this, it) }),
            ui.flow(
                ui.button(tr("Save a debug report now")) { saveDebugReport() },
                ui.button(tr("Exportar logs")) { openLogExport() },
            ),
        )
    }

    private fun buildDriversPage(): View = scrolling(
        ui.header(tr("GPU / Turnip"), *drivers.actions()),
        ui.dim(tr("Mainline Turnip V32 é o driver padrão para Adreno 8xx.")),
        drivers.list,
        ui.dim(tr("A engrenagem da capa permite substituir cada opção global.")),
    ).also { drivers.refresh() }

    private fun buildControlsPage(): View = scrolling(
        ui.header(tr("Controles")),
        ui.panel(null,
            ui.switchLine(tr("Controles na tela"), settings.touchControlsEnabled,
                tr("O menu ⋯ durante o jogo permite alterar a HUD e sair com segurança.")) { settings.touchControlsEnabled = it }.view),
        ui.panel(tr("HUD DE DESEMPENHO"),
            ui.switchLine(tr("Exibir HUD no jogo"), settings.hudEnabled,
                tr("Faixa discreta, posicionada fora dos controles virtuais.")) { settings.hudEnabled = it }.view),
        ui.radioRows(HudMode.entries.map { mode ->
            // "Name · what it shows"
            val text = when (mode) {
                HudMode.FULL -> tr("Completa  ·  FPS, frame time, GPU, CPU, RAM, swap, bateria")
                HudMode.COMPACT -> tr("Compacta  ·  FPS, GPU, temperatura e RAM")
                HudMode.MINIMAL -> tr("Mínima  ·  apenas FPS")
            }
            Triple(mode, text.substringBefore("·").trim(), text.substringAfter("·", "").trim())
        }, settings.hudMode) { settings.hudMode = it },
    )

    private fun presentationPanel(title: String, help: String, group: PresentationOptions.Group): View =
        ui.panel(tr(title), ui.dim(tr(help)),
            *PresentationOptions.entries.filter { it.group == group }.map(::presentationChoice).toTypedArray())

    /** After a debug session, or on request: the whole report as one zip in the debug folder. */
    private fun saveDebugReport() {
        worker.execute {
            try {
                val report = DebugSession.export(this)
                val summary = DebugSession.summary(this)
                mainHandler.post { if (!isFinishing && !isDestroyed) showDebugReport(report, summary) }
            } catch (e: Exception) {
                Log.e("YasminDebug", "Debug report failed", e)
                val text = tr("Log export failed: %1\$s", e.message ?: e.javaClass.simpleName)
                mainHandler.post { if (!isFinishing && !isDestroyed) showMessage(text) }
            }
        }
    }

    private fun showDebugReport(report: File, summary: SessionSummary?) {
        fun number(value: Double?) = value?.let { String.format(resources.configuration.locales[0], "%.1f", it) } ?: "--"
        val text = listOfNotNull(
            summary?.let {
                tr("Duration %1\$s · average %2\$s FPS · lowest %3\$s FPS · hottest %4\$s °C",
                    android.text.format.DateUtils.formatElapsedTime(it.seconds), number(it.averageFps),
                    number(it.lowFps), number(it.maxTempC))
            },
            if (summary?.gpuLost == true) tr("A GPU crash was recorded.") else null,
            tr("Debug report saved: %1\$s", report.path),
        ).joinToString("\n\n")
        AlertDialog.Builder(this).setTitle(tr("Debug report ready")).setMessage(text)
            .setNegativeButton(tr("Close"), null)
            .setPositiveButton(tr("Share")) { _, _ -> startActivity(ReportProvider.shareIntent(this, report)) }
            .open()
    }

    private fun selectLauncherLanguage(tag: String) {
        if (tag == LauncherLocale.current(this)) return
        LauncherLocale.select(this, tag)
        page = PAGE_SETTINGS
        settingsTab = 0
        recreate()
    }

    private fun presentationChoice(entry: PresentationOptions.Entry): View =
        PresentationChoiceRow.create(this,ui,entry,entry.choices,
            entry.valid(settings.presentationOption(entry.key,entry.fallback)) ?: entry.fallback) { value ->
            value?.let { settings.setPresentationOption(entry.key,it) }
        }

    private fun onScanRequested() {
        if (!Environment.isExternalStorageManager()) {
            showMessage(this@MainActivity.tr("Grant all-files access before scanning."))
            return
        }
        scanGames(settings.gamesRoot)
    }

    /** First run: create the default games folder so the picker and the scan start somewhere useful. */
    private fun ensureDefaultGamesFolder() {
        if (settings.gamesRoot != LauncherSettings.DEFAULT_GAMES_ROOT) return
        val folder = File(LauncherSettings.DEFAULT_GAMES_ROOT)
        if (!folder.isDirectory && !folder.mkdirs()) {
            showMessage(this@MainActivity.tr("Could not create %1\$s; choose a games folder instead.", folder.path))
        }
    }

    private fun pickPs5Pkg() {
        if (PkgInstallService.isRunning) {
            AlertDialog.Builder(this).setTitle(tr("Cancel the installation?"))
                .setPositiveButton(tr("Keep installing"), null)
                .setNegativeButton(tr("Cancelar")) { _, _ -> PkgInstallService.cancel(this) }.open()
            return
        }
        if (!Environment.isExternalStorageManager()) {
            openAllFilesAccessSettings()
            return
        }
        if (Build.VERSION.SDK_INT >= 33) {
            // Only for the progress notification; the installation works without it.
            requestPermissions(arrayOf(android.Manifest.permission.POST_NOTIFICATIONS), REQUEST_NOTIFICATIONS)
        }
        if (StorageVolumes.list(this).size > 1) choosePkgVolume()
        else browsePkgFolder(Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS))
    }

    /** Internal storage (opens in Download), SD card or USB drive. */
    private fun choosePkgVolume() {
        val volumes = StorageVolumes.list(this)
        AlertDialog.Builder(this).setTitle(tr("Choose a storage"))
            .setItems(volumes.map(::volumeLabel).toTypedArray()) { _, index ->
                val volume = volumes[index]
                browsePkgFolder(if (volume.removable) volume.root else
                    Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS))
            }
            .setNeutralButton(tr("Arquivos do Android")) { _, _ -> openPkgDocument() }
            .setNegativeButton(tr("Cancelar"), null).open()
    }

    private fun volumeLabel(volume: StorageLocation): String =
        tr("%1\$s (%2\$s free)", volume.label, PkgInstaller.gib(volume.freeBytes))

    private fun browsePkgFolder(folder: File) {
        val children = folder.listFiles()?.filter {
            !it.name.startsWith(".") && (it.isDirectory || it.isFile && it.extension.equals("pkg", true))
        }?.sortedWith(compareBy<File> { !it.isDirectory }.thenBy { it.name.lowercase() }).orEmpty()
        val volumes = StorageVolumes.list(this)
        val atVolumeRoot = volumes.any { it.root == folder }
        val parent = folder.parentFile?.takeIf { !atVolumeRoot && it.canRead() }
        val up: (() -> Unit)? = when {
            parent != null -> ({ browsePkgFolder(parent) })
            volumes.size > 1 -> ::choosePkgVolume
            else -> null
        }
        val labels = listOfNotNull(up?.let { tr("↑ Pasta acima") }) +
            children.map { if (it.isDirectory) it.name + "/" else it.name + "  ·  " + PkgInstaller.gib(it.length()) }
        AlertDialog.Builder(this).setTitle(folder.path)
            .setItems(labels.toTypedArray()) { _, index ->
                if (up != null && index == 0) up()
                else {
                    val file = children[index - if (up == null) 0 else 1]
                    if (file.isDirectory) browsePkgFolder(file)
                    else choosePkgDestination(android.net.Uri.fromFile(file), PkgKind.of(file))
                }
            }
            .setNeutralButton(tr("Arquivos do Android")) { _, _ -> openPkgDocument() }
            .setNegativeButton(tr("Cancelar"), null).open()
    }

    private fun openPkgDocument() {
        val picker = Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
        try {
            startActivityForResult(picker, REQUEST_PICK_PKG)
        } catch (e: android.content.ActivityNotFoundException) {
            showMessage(this@MainActivity.tr("Seletor de arquivos indisponível."))
        }
    }

    /** [kind] is null for a file from the Android picker; the service checks that one itself. */
    private fun choosePkgDestination(uri: android.net.Uri, kind: PkgKind? = null) {
        if (kind != null && kind != PkgKind.PS5) {
            val error = if (kind == PkgKind.PS4) PkgError.PS4_PACKAGE else PkgError.NOT_A_PACKAGE
            val text = PkgInstallService.describe(this, PkgInstallException(error))
            showMessage(text)
            AlertDialog.Builder(this).setTitle(tr("Instalar PKG")).setMessage(text).setPositiveButton("OK", null).open()
            return
        }
        val volumes = StorageVolumes.list(this)
        if (volumes.size <= 1) {
            PkgInstallService.start(this, uri, File(settings.gamesRoot))
            return
        }
        AlertDialog.Builder(this).setTitle(tr("Choose where to install"))
            .setItems(volumes.map(::volumeLabel).toTypedArray()) { _, index ->
                PkgInstallService.start(this, uri, StorageVolumes.gamesFolderOn(volumes[index].root, settings.gamesRoot))
            }
            .setNegativeButton(tr("Cancelar"), null).open()
    }

    private fun renderPkgState(state: PkgState) {
        installPanel.visibility = if (state is PkgState.Running) View.VISIBLE else View.GONE
        when (state) {
            is PkgState.Idle -> return
            is PkgState.Running -> {
                installTitle.text = state.progress.title ?: tr("Instalar PKG")
                installText.text = PkgInstallService.progressText(this, state.progress)
                installBar.isIndeterminate = state.progress.percent < 0
                installBar.progress = state.progress.percent.coerceAtLeast(0)
            }
            is PkgState.Done -> {
                showMessage(tr("PKG installed: %1\$s", state.title))
                onScanRequested()
            }
            is PkgState.Failed -> {
                val text = tr("PKG installation failed: %1\$s", state.message)
                showMessage(text)
                AlertDialog.Builder(this).setTitle(tr("Instalar PKG")).setMessage(text).setPositiveButton("OK", null).open()
            }
        }
        PkgInstallService.acknowledge()
    }

    private fun openFolderPicker() {
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT_TREE)
        StoragePaths.nearestExistingFolder(settings.gamesRoot)
            ?.let(StoragePaths::initialUriFor)
            ?.let { intent.putExtra(DocumentsContract.EXTRA_INITIAL_URI, it) }
        try {
            startActivityForResult(intent, REQUEST_PICK_GAMES_FOLDER)
        } catch (e: ActivityNotFoundException) {
            showMessage(this@MainActivity.tr("No folder picker is available on this device."))
        }
    }

    /** User chooses a destination (including Download); the app never needs root access. */
    private fun openLogExport() {
        val intent = Intent(Intent.ACTION_CREATE_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "application/zip"
            putExtra(Intent.EXTRA_TITLE, Diagnostics.suggestedFileName())
        }
        try {
            startActivityForResult(intent, REQUEST_EXPORT_LOGS)
        } catch (e: ActivityNotFoundException) {
            showMessage(this@MainActivity.tr("No document picker is available for exporting logs."))
        }
    }

    @Deprecated("Platform Activity result API; this launcher has no AndroidX dependency.")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode == REQUEST_PICK_PKG) {
            if (resultCode == RESULT_OK) data?.data?.let { choosePkgDestination(it) }
            return
        }
        if (requestCode == REQUEST_EXPORT_LOGS) {
            if (resultCode == RESULT_OK) {
                data?.data?.let { destination ->
                    showMessage(this@MainActivity.tr("Exporting logs…"))
                    worker.execute {
                        val outcome = try {
                            Diagnostics.export(this, destination)
                        } catch (e: Exception) {
                            Log.e("YasminDiagnostics", "Log export failed", e)
                            this@MainActivity.tr("Log export failed: %1\$s", e.message ?: e.javaClass.simpleName)
                        }
                        mainHandler.post { if (!isFinishing) showMessage(outcome) }
                    }
                }
            }
            return
        }
        if (requestCode == GpuDriverPanel.REQUEST_PICK_DRIVER && resultCode == RESULT_OK) {
            data?.data?.let(drivers::onPicked)
            return
        }
        if (requestCode != REQUEST_PICK_GAMES_FOLDER || resultCode != RESULT_OK) return
        val path = data?.data?.let(StoragePaths::treeUriToPath)
        if (path == null) {
            showMessage(this@MainActivity.tr("Pick a folder on device storage or an SD card (cloud folders can't be used)."))
            return
        }
        settings.gamesRoot = path
        folderPath.text = path
        onScanRequested()
    }

    /** Scans off the main thread. Only the most recent request may update the list. */
    private fun scanGames(root: String) {
        val request = ++scanRequest
        scanStatus.text = this@MainActivity.tr("Scanning games in %1\$s …", root)
        worker.execute {
            val result = try {
                GameLibrary.scan(File(root), StorageVolumes.extraRoots(StorageVolumes.list(this).map { it.root }, root))
            } catch (e: Exception) {
                Log.e("YasminGameScan", "Scan failed for $root", e)
                ScanResult.Failure(this@MainActivity.tr("Scan error in %1\$s: %2\$s", root, e.message ?: e.javaClass.simpleName))
            }
            mainHandler.post {
                if (request == scanRequest && !isFinishing) renderScan(result)
            }
        }
    }

    private fun renderScan(result: ScanResult) {
        library.show((result as? ScanResult.Found)?.games.orEmpty(), settings.lastGame)
        adbGame?.let { wanted ->
            adbGame = null
            val game = library.games.firstOrNull { it.path == wanted || wanted.equals(it.titleId, ignoreCase = true) }
            Log.i("YasminDebug", if (game == null) "adb run: no game $wanted" else "adb run: ${game.path}")
            if (game != null) launch(game)
        }
        when (result) {
            is ScanResult.Failure -> scanStatus.text = this@MainActivity.tr("Scan failed: %1\$s", this@MainActivity.trDetail(result.message))
            is ScanResult.Found -> {
                val diagnostics = result.diagnostics
                val summary = this@MainActivity.tr("%1\$s folders checked", diagnostics.visitedDirectories)
                val warnings = mutableListOf<String>()
                if (diagnostics.unreadableDirectories.isNotEmpty()) {
                    warnings += this@MainActivity.tr("%1\$s folders could not be read (first: %2\$s)", diagnostics.unreadableDirectories.size, diagnostics.unreadableDirectories.first())
                }
                if (diagnostics.depthLimitedDirectories > 0) {
                    warnings += this@MainActivity.tr("scan depth limit reached")
                }
                if (diagnostics.hitDirectoryLimit) {
                    warnings += this@MainActivity.tr("scan stopped at folder limit")
                }
                val detail = (listOf(summary) + warnings).joinToString("; ")
                if (result.games.isEmpty()) {
                    scanStatus.text = this@MainActivity.tr("No games in %1\$s. %2\$s. Choose a folder containing games or their subfolders.", settings.gamesRoot, detail)
                } else {
                    scanStatus.text = this@MainActivity.tr("%1\$s game(s) found (%2\$s).", result.games.size, detail)
                }
            }
        }
    }

    private fun confirmPrepareShaders(game: GameEntry) {
        AlertDialog.Builder(this)
            .setTitle(tr("Prepare shaders"))
            .setMessage(tr("Translates the shaders recorded in earlier play in advance, so the game does not have to do it while you play. The first time this can take several minutes; keep the device charged and cool. Repeat it after an app or driver update."))
            .setPositiveButton(tr("Prepare")) { _, _ ->
                ShaderPreparation.begin(this)
                launch(game, prepareShaders = true)
            }
            .setNegativeButton(tr("Cancel"), null)
            .open()
    }

    private fun launch(game: GameEntry, prepareShaders: Boolean = false) {
        val perGame = settings.gameSettings(game.path).forTitle(game.titleId)
        var dsPatchFile: File? = null
        // Host graphics defaults remain unchanged. The only modification is a
        // title-scoped, managed guest engine config block which is reversible.
        if (game.titleId.equals("PPSA01341", ignoreCase = true)) {
            val firstBoot = perGame.demonsSoulsSkipPrompts && !perGame.demonsSoulsNexusRoute
            val effects = perGame.dsNoSpotShadows || perGame.dsNoLocalLightShadows || perGame.dsNoParticles || perGame.dsCameraDown ||
                perGame.dsNoSsr || perGame.dsNoRemainingShadows
            if (firstBoot || perGame.demonsSouls720p || effects) {
                val prepared = DemonsSoulsFirstBootPatch.prepare(File(game.path),
                    File(filesDir, "game-patches"), firstBoot, perGame.demonsSouls720p,
                    perGame.dsNoSpotShadows, perGame.dsNoParticles, cameraDown = perGame.dsCameraDown,
                    noSsr = perGame.dsNoSsr, noRemainingShadows = perGame.dsNoRemainingShadows,
                    noLocalLightShadows = perGame.dsNoLocalLightShadows)
                dsPatchFile = prepared.path
                if (dsPatchFile == null) {
                    val reason = this@MainActivity.tr("Demon's Souls memory patch not applied: %1\$s", prepared.error ?: this@MainActivity.tr("unknown error"))
                    Log.w("YasminDSBoot", reason)
                    showMessage(reason)
                    if (perGame.demonsSouls720p || effects) return
                } else {
                    Log.i("YasminDSBoot", "Verified memory patch: " + prepared.verifiedMapping)
                }
            }
            // The exact PC workaround for fog freeze is to decline the
            // Tutorial journey, NOT to force DemoLoopA (which enters it).
            // Remove the conflicting managed block before writing the new one.
            val flow = DemonsSoulsDemoFlow.configure(
                File(game.path), perGame.demonsSoulsDemoFlow && !perGame.demonsSoulsNexusRoute
            )
            if (!flow.ok) {
                Log.w("YasminDSConfig", flow.message)
                showMessage(this@MainActivity.tr("Configuration could not be prepared. See the diagnostic logs."))
                return
            }
            val nexus = DemonsSoulsNexusFlow.configure(
                File(game.path), perGame.demonsSoulsNexusRoute
            )
            if (!nexus.ok) {
                Log.w("YasminDSConfig", nexus.message)
                showMessage(this@MainActivity.tr("Configuration could not be prepared. See the diagnostic logs."))
                return
            }
            // Restore the game's real GPU index-culling path, as in Chen's
            // running PPSA01341 renderer. Remove only the managed experimental
            // +doIndexBufferCulling=0 / +doSunShadowIndexBufferCulling=0 block.
            val matrix = perGame.demonsSoulsMatrix.coerceIn(0, 8)
            val geometry = DemonsSoulsGeometryFlow.configure(File(game.path), game.titleId, matrix == 1 || matrix == 2, matrix)
            if (!geometry.ok) {
                Log.w("YasminDSConfig", geometry.message)
                showMessage(this@MainActivity.tr("Configuration could not be prepared. See the diagnostic logs."))
                return
            }
            // Undo any managed fog override left by the unverified experimental
            // build. The fog switch did not cause the PC fork's 3D rendering to work.
            // Keep this one-time cleanup so upgrades restore original game behavior.
            val fog = DemonsSoulsFogFlow.configure(File(game.path), false)
            if (!fog.ok) {
                Log.w("YasminDSFogRollback", fog.message)
                showMessage(fog.message)
                AlertDialog.Builder(this)
                    .setTitle(this@MainActivity.tr("Não foi possível restaurar a névoa"))
                    .setMessage(fog.message + "\n" + this@MainActivity.tr("Os arquivos não serão sobrescritos. O jogo não será iniciado com uma configuração de névoa desconhecida."))
                    .setPositiveButton("OK", null)
                    .open()
                return
            }
            val display = DemonsSoulsDisplayMode.configureGroupedGamePatches(File(game.path),
                perGame.demonsSouls1080p || perGame.demonsSouls720p,
                requirePerfFiles = perGame.demonsSouls720p,
                shadows = perGame.dsNoSpotShadows, reflectionsWater = perGame.dsNoSsr,
                details = perGame.dsNoParticles)
            if (!display.ok) {
                // Never boot with an old managed fog cut when restoration
                // cannot be verified; preserve unknown user edits and explain why.
                Log.w("YasminDSDisplay", display.message)
                showMessage(display.message)
                AlertDialog.Builder(this)
                    .setTitle(this@MainActivity.tr("Configuração gráfica não aplicada"))
                    .setMessage(display.message + "\n" + this@MainActivity.tr("Os arquivos originais foram preservados. Verifique os arquivos do jogo antes de iniciar."))
                    .setPositiveButton("OK", null)
                    .open()
                return
            } else {
                Log.i("YasminDSDisplay", display.message)
            }
            Log.i("YasminDSMatrix", "mode=$matrix, managed geometry switch=" + (matrix == 1 || matrix == 2))
            if (flow.changed || nexus.changed) {
                Log.i("YasminDSBoot", if (perGame.demonsSoulsNexusRoute)
                    "PC Nexus route active: FullGame + force skip-tutorial option"
                    else if (perGame.demonsSoulsDemoFlow)
                    "DemoLoopA tutorial enabled" else "Managed tutorial/Nexus blocks removed")
            }
        }
        val options = LaunchOptions.resolve(
            globalResolution = settings.resolution,
            globalHud = settings.hudEnabled,
            globalTouch = settings.touchControlsEnabled,
            game = perGame,
            globalRenderScale = settings.renderScale,
            globalShadowScale = settings.shadowScale,
            globalGpuTurbo = settings.gpuTurbo,
            globalHudMode = settings.hudMode,
            titleId = game.titleId,
        )
        var args = LaunchArgs.forSettings(game.path, game.titleId, options, perGame,
            drivers.driverDirFor(game.path))
        args += arrayOf(ConsoleLanguage.FLAG,
            ConsoleLanguage.resolve(settings.consoleLanguage, resources.configuration.locales[0]).toString())
        dsPatchFile?.let { args += arrayOf("--game-patch", it.absolutePath) }
        if (game.titleId.equals("PPSA01341", ignoreCase = true)) {
            // Before starting the guest; only the checksum-valid, exact bad saved
            // position established by #774 can be recovered. All other saves stay intact.
            val result = DemonsSoulsSpawnRecovery.recover(File(game.path), filesDir)
            result.warnings.forEach { Log.w("YasminDSSpawn", it) }
            if (result.recovered > 0) {
                val note = this@MainActivity.tr("Demon's Souls: invalid tutorial spawn recovered; original backed up in spawn-recovery.")
                Log.i("YasminDSSpawn", note)
                android.widget.Toast.makeText(this, note, android.widget.Toast.LENGTH_LONG).show()
            } else if (result.warnings.isNotEmpty()) {
                android.widget.Toast.makeText(this, result.warnings.first(), android.widget.Toast.LENGTH_LONG).show()
            }
        }
        startActivity(
            Intent(this, GameActivity::class.java)
                .putExtra(LaunchArgs.EXTRA_GAME_ARGS, args)
                .putExtra(LaunchArgs.EXTRA_GAME_PATH, game.path)
                .putExtra(LaunchArgs.EXTRA_ENV, (settings.presentationEnv(perGame.presentationOverrides) + options.env.map { it.toString() }).toTypedArray())
                .putExtra(LaunchArgs.EXTRA_HUD, options.hud)
                .putExtra(LaunchArgs.EXTRA_HUD_MODE, options.hudMode.storageValue)
                .putExtra(LaunchArgs.EXTRA_TOUCH_CONTROLS, options.touchControls)
                .putExtra(LaunchArgs.EXTRA_PREPARE_SHADERS, prepareShaders),
        )
    }

    private fun refreshStorageState() {
        val granted = Environment.isExternalStorageManager()
        storageStatus.text = if (granted) {
            this@MainActivity.tr("All-files access: granted")
        } else {
            this@MainActivity.tr("All-files access: not granted. Games live on shared storage, so the launcher needs it.")
        }
        grantButton.visibility = if (granted) View.GONE else View.VISIBLE
        emptyGrantButton.visibility = grantButton.visibility
    }

    private fun openAllFilesAccessSettings() {
        val appScoped = Intent(
            Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
            Uri.fromParts("package", packageName, null),
        )
        try {
            startActivity(appScoped)
        } catch (e: ActivityNotFoundException) {
            try {
                startActivity(Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION))
            } catch (missing: ActivityNotFoundException) {
                showMessage(this@MainActivity.tr("Ative o acesso a todos os arquivos nas configurações do Android para YasminS5."))
            }
        }
    }

    private fun showMessage(text: String) {
        mainHandler.removeCallbacks(hideNotice)
        notice.text = text
        notice.visibility = if (text.isEmpty()) View.GONE else View.VISIBLE
        // Long paths and reasons need longer than a glance.
        mainHandler.postDelayed(hideNotice, 4_000L + 60L * text.length)
    }

    private companion object {
        const val PAGE_LIBRARY = 0
        const val PAGE_SETTINGS = 1
        const val PAGE_CONTROLS = 3
        const val REQUEST_PICK_GAMES_FOLDER = 1
        const val REQUEST_PICK_PKG = 973
        const val REQUEST_NOTIFICATIONS = 974
        const val ADB_LAUNCH = "com.kytyps5.android.debug.AdbLaunch"
        const val REQUEST_EXPORT_LOGS = 4
        const val COVER_DP = 256
    }
}
