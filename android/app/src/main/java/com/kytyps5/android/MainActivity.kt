package com.kytyps5.android

import android.app.Activity
import android.app.AlertDialog
import android.content.ActivityNotFoundException
import android.content.Intent
import android.graphics.Typeface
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
import android.view.ViewGroup
import android.widget.Button
import android.widget.CheckBox
import android.widget.CompoundButton
import android.widget.GridView
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.ScrollView
import android.widget.LinearLayout
import android.widget.RadioButton
import android.widget.RadioGroup
import android.widget.TextView
import com.kytyps5.android.hud.HudMode
import com.kytyps5.android.input.OverlayProfileStore
import com.kytyps5.android.library.CoverLoader
import com.kytyps5.android.library.GameGridAdapter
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

    private var librarySelected = true
    private var settingsTab = 0

    override fun onSaveInstanceState(outState: Bundle) {
        outState.putBoolean("launcher_library_selected", librarySelected)
        outState.putInt("launcher_settings_tab", settingsTab)
        super.onSaveInstanceState(outState)
    }

    private lateinit var settings: LauncherSettings
    private lateinit var drivers: GpuDriverPanel
    private val worker: ExecutorService = Executors.newSingleThreadExecutor()
    private val mainHandler = Handler(Looper.getMainLooper())
    private var scanRequest = 0
    private var storageDialog: AlertDialog? = null

    private lateinit var nativeStatus: TextView
    private lateinit var storageStatus: TextView
    private lateinit var grantButton: Button
    private lateinit var folderPath: TextView
    private lateinit var resolutionGroup: RadioGroup
    private lateinit var renderScaleGroup: RadioGroup
    private lateinit var shadowScaleGroup: RadioGroup
    private lateinit var message: TextView
    private lateinit var scanStatus: TextView
    private lateinit var covers: CoverLoader
    private lateinit var grid: GameGridAdapter
    private lateinit var gameSettings: GameSettingsDialog
    private var pkgButton: Button? = null
    /** Title ID or path that `tools/yasmin-adb.sh run` asked for; started once the scan finds it. */
    private var adbGame: String? = null

    private val Int.dp: Int get() = (this * resources.displayMetrics.density).toInt()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        librarySelected = savedInstanceState?.getBoolean("launcher_library_selected", true) ?: true
        settingsTab = savedInstanceState?.getInt("launcher_settings_tab", 0)?.coerceIn(0, 3) ?: 0
        settings = LauncherSettings(this)
        drivers = GpuDriverPanel(
            activity = this,
            settings = settings,
            worker = worker,
            post = { mainHandler.post(it) },
            showMessage = ::showMessage,
            label = { label(it) },
        )
        covers = CoverLoader(targetPx = COVER_DP.dp)
        grid = GameGridAdapter(this, covers, COVER_DP.dp, onPlay = ::launch, onSettings = { gameSettings.show(it) })
        gameSettings = GameSettingsDialog(
            activity = this,
            settings = settings,
            layouts = OverlayProfileStore(File(filesDir, OverlayProfileStore.DIRECTORY_NAME)),
            presets = GamePresets(this, settings),
            driverLabel = { drivers.gameButtonText(it.path) },
            chooseDriver = { game, done -> drivers.chooseForGame(game, done) },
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
            .create().also { it.show() }
    }

    /** Installs the bundled Turnip on Adreno 8xx on first run (off the main thread: EGL probe + unzip). */
    private fun applyDefaultGpuDriver() {
        val setup = DefaultGpuDriverSetup(this, settings, drivers.store)
        worker.execute {
            val changed = setup.apply()
            mainHandler.post {
                drivers.refresh()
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
        worker.shutdownNow()
        covers.shutdown()
        super.onDestroy()
    }


    /** Native Android recreation of the approved landscape HTML prototype. */
    private fun buildUi(): View {
        window.statusBarColor = Color.rgb(10, 21, 37)
        window.navigationBarColor = Color.rgb(10, 21, 37)
        nativeStatus = label(if (NativeLibrary.isInstalled(this)) this@MainActivity.tr("● Core ativo") else
            this@MainActivity.tr("Core ausente: %1\$s", NativeLibrary.FILE_NAME), sizeSp = 12f).apply {
            setTextColor(if (NativeLibrary.isInstalled(this@MainActivity)) Color.rgb(126, 226, 168) else Color.rgb(255, 165, 170))
        }
        storageStatus = label("", sizeSp = 12f)
        grantButton = dashboardButton(this@MainActivity.tr("Permitir acesso aos arquivos"), true) { openAllFilesAccessSettings() }
        folderPath = label(settings.gamesRoot, sizeSp = 11f, secondary = true).apply {
            maxLines = 2
            ellipsize = android.text.TextUtils.TruncateAt.MIDDLE
        }
        resolutionGroup = buildResolutionGroup()
        renderScaleGroup = buildRenderScaleGroup()
        shadowScaleGroup = buildShadowScaleGroup()
        message = label("", sizeSp = 12f).apply {
            setTextColor(Color.rgb(120, 219, 255))
            visibility = View.GONE
        }
        scanStatus = label(this@MainActivity.tr("Verificando jogos..."), sizeSp = 12f, secondary = true)

        val libraryNav = dashboardButton(this@MainActivity.tr("▦ Biblioteca"), icon = R.drawable.ic_library) {}
        val settingsNav = dashboardButton(this@MainActivity.tr("⚙ Configurações"), icon = R.drawable.ic_settings) {}
        val topBar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(14.dp, 5.dp, 14.dp, 5.dp)
            setBackgroundColor(Color.rgb(12, 25, 44))
            addView(ImageView(context).apply { setImageResource(R.drawable.ic_logo) }, LinearLayout.LayoutParams(30.dp, 30.dp))
            addView(label("YasminS5 · " + packageManager.getPackageInfo(packageName, 0).versionName, sizeSp = 18f, bold = true).apply {
                setPadding(8.dp, 0, 0, 0)
            }, LinearLayout.LayoutParams(0, -2, 1f))
            addView(libraryNav, LinearLayout.LayoutParams(-2, 40.dp).apply { marginEnd = 6.dp })
            addView(settingsNav, LinearLayout.LayoutParams(-2, 40.dp).apply { marginEnd = 8.dp })
            addView(nativeStatus)
        }

        val gameGrid = GridView(this).apply {
            adapter = grid
            numColumns = GridView.AUTO_FIT
            columnWidth = 220.dp
            stretchMode = GridView.STRETCH_COLUMN_WIDTH
            verticalSpacing = 8.dp
            horizontalSpacing = 8.dp
            addOnLayoutChangeListener { _, _, top, _, bottom, _, oldTop, _, oldBottom ->
                if (bottom - top != oldBottom - oldTop) grid.setAvailableHeight(bottom - top)
            }
            clipToPadding = true
            slimScrollBar()
            selector = android.graphics.drawable.ColorDrawable(Color.TRANSPARENT)
        }
        val emptyState = label(this@MainActivity.tr("Nenhum jogo encontrado. Escolha a pasta do jogo."),
            secondary = true).apply {
            gravity = Gravity.CENTER
        }
        val libraryPage = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(12.dp, 6.dp, 6.dp, 0)
            addView(LinearLayout(context).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                addView(label(this@MainActivity.tr("Meus jogos"), sizeSp = 18f, bold = true),
                    LinearLayout.LayoutParams(0, -2, 1f))
                addView(dashboardButton(this@MainActivity.tr("+ Pasta"), true) { openFolderPicker() },
                    LinearLayout.LayoutParams(-2, 40.dp).apply { marginEnd = 6.dp })
                addView(dashboardButton(this@MainActivity.tr("Instalar PKG")) { pickPs5Pkg() }.also { pkgButton = it },
                    LinearLayout.LayoutParams(-2, 40.dp).apply { marginEnd = 6.dp })
                addView(dashboardButton(this@MainActivity.tr("↻ Atualizar"), icon = R.drawable.ic_refresh) { onScanRequested() },
                    LinearLayout.LayoutParams(-2, 40.dp).apply { marginEnd = 6.dp })
                addView(dashboardButton(this@MainActivity.tr("Exportar logs")) { openLogExport() },
                    LinearLayout.LayoutParams(-2, 40.dp).apply { marginEnd = 6.dp })
            }, LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = 8.dp })
            addView(FrameLayout(context).apply {
                addView(gameGrid, FrameLayout.LayoutParams(-1, -1))
                addView(emptyState, FrameLayout.LayoutParams(-1, -2, Gravity.CENTER))
                gameGrid.emptyView = emptyState
            }, LinearLayout.LayoutParams(-1, 0, 1f))
        }
        // Below both pages: actions in Settings report here too.
        val footer = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(12.dp, 0, 12.dp, 2.dp)
            scanStatus.maxLines = 1
            scanStatus.ellipsize = android.text.TextUtils.TruncateAt.END
            message.maxLines = 2
            message.ellipsize = android.text.TextUtils.TruncateAt.END
            addView(scanStatus, LinearLayout.LayoutParams(0, -2, 1f))
            addView(message, LinearLayout.LayoutParams(0, -2, 1f))
        }

        val generalPage = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(dashboardPanel(this@MainActivity.tr("Launcher language"), this@MainActivity.tr("Choose the language used in the launcher and game menus."),
                dashboardButton(LauncherLocale.selectedLabel(this@MainActivity)) { chooseLauncherLanguage() },
            ))
            addView(dashboardPanel(this@MainActivity.tr("BIBLIOTECA E ARMAZENAMENTO"), this@MainActivity.tr("Pasta dos jogos e permissões de acesso."),
                label(this@MainActivity.tr("Pasta atual:"), bold = true),
                folderPath, storageStatus, grantButton,
                LinearLayout(context).apply {
                    addView(dashboardButton(this@MainActivity.tr("Escolher pasta")) { openFolderPicker() },
                        LinearLayout.LayoutParams(0, 42.dp, 1f).apply { marginEnd = 8.dp })
                    addView(dashboardButton(this@MainActivity.tr("Exportar diagnósticos")) { openLogExport() },
                        LinearLayout.LayoutParams(0, 42.dp, 1f))
                },
            ))
            addView(dashboardPanel(this@MainActivity.tr("DESEMPENHO"), this@MainActivity.tr("Ajustes rápidos do sistema."),
                toggle(this@MainActivity.tr(GameSettingsDialog.GPU_TURBO_LABEL), settings.gpuTurbo) { settings.gpuTurbo = it },
            ))
            addView(dashboardPanel(this@MainActivity.tr("DEBUG"),
                this@MainActivity.tr("Records logs from the next game start. Files: %1\$s", DebugSession.folder(this@MainActivity).path),
                *debugLevelViews(),
                toggle(this@MainActivity.tr("Also save the game's shaders (large)"), DebugSession.config(this@MainActivity).dumpShaders) {
                    DebugSession.setDumpShaders(this@MainActivity, it)
                },
                dashboardButton(this@MainActivity.tr("Save a debug report now")) { saveDebugReport() },
            ))
        }

        val videoPage = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(dashboardPanel(this@MainActivity.tr("VÍDEO"), this@MainActivity.tr("Resolução de saída e escala de renderização."),
                label(this@MainActivity.tr("Resolução de saída"), bold = true), resolutionGroup,
                label(this@MainActivity.tr("Resolução interna (Vulkan)"), bold = true), renderScaleGroup,
                label(this@MainActivity.tr("Referência: 1080p nativo. Em jogos com outra resolução interna, os valores são proporcionais. A saída não muda."), sizeSp = 12f, secondary = true),
                label(this@MainActivity.tr("Sombras: acompanhar escala interna (experimental)"), bold = true), shadowScaleGroup,
            ))
            addView(dashboardPanel(this@MainActivity.tr("APRESENTAÇÃO"), this@MainActivity.tr("Ampliação e efeitos da imagem final."),
                *PresentationOptions.entries.filter { it.group==PresentationOptions.Group.GRAPHICS }.map(::presentationChoice).toTypedArray(),
            ))
            addView(dashboardPanel(this@MainActivity.tr("PÓS-PROCESSAMENTO"), this@MainActivity.tr("Padrões globais; cada jogo pode substituí-los."),
                *PresentationOptions.entries.filter { it.group==PresentationOptions.Group.POST }.map(::presentationChoice).toTypedArray(),
            ))
        }

        val gpuPanel = drivers.build(onChanged = {})
        val gpuPage = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(dashboardPanel(this@MainActivity.tr("TURNIP / VULKAN"), this@MainActivity.tr("Escolha o driver global ou importe um Turnip ZIP."),
                label(this@MainActivity.tr("Mainline Turnip V32 é o driver padrão para Adreno 8xx."),
                    sizeSp = 12f, secondary = true),
                gpuPanel,
            ))
            addView(dashboardPanel(this@MainActivity.tr("DESEMPENHO"), this@MainActivity.tr("Padrões globais de renderização e apresentação."),
                *PresentationOptions.entries.filter { it.group==PresentationOptions.Group.PERFORMANCE }.map(::presentationChoice).toTypedArray(),
            ))
            addView(dashboardPanel(this@MainActivity.tr("POR JOGO"), this@MainActivity.tr("A engrenagem da capa permite substituir cada opção global.")))
        }

        val modeGroup = RadioGroup(this).apply {
            orientation = RadioGroup.VERTICAL
            HudMode.entries.forEach { hudMode ->
                addView(RadioButton(context).apply {
                    id = View.generateViewId()
                    text = when (hudMode) {
                        HudMode.FULL -> this@MainActivity.tr("Completa  ·  FPS, frame time, GPU, CPU, RAM, swap, bateria")
                        HudMode.COMPACT -> this@MainActivity.tr("Compacta  ·  FPS, GPU, temperatura e RAM")
                        HudMode.MINIMAL -> this@MainActivity.tr("Mínima  ·  apenas FPS")
                    }
                    tag = hudMode
                    isChecked = hudMode == settings.hudMode
                })
            }
            setOnCheckedChangeListener { _, id ->
                (findViewById<View>(id)?.tag as? HudMode)?.let { settings.hudMode = it }
            }
        }
        val controlsPage = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(dashboardPanel(this@MainActivity.tr("HUD DE DESEMPENHO"), this@MainActivity.tr("Faixa discreta, posicionada fora dos controles virtuais."),
                toggle(this@MainActivity.tr("Exibir HUD no jogo"), settings.hudEnabled) { settings.hudEnabled = it },
                modeGroup,
            ))
            addView(dashboardPanel(this@MainActivity.tr("CONTROLES"), this@MainActivity.tr("Controles virtuais e configurações durante o jogo."),
                toggle(this@MainActivity.tr("Controles na tela"), settings.touchControlsEnabled) { settings.touchControlsEnabled = it },
                label(this@MainActivity.tr("O menu ⋯ durante o jogo permite alterar a HUD e sair com segurança."),
                    sizeSp = 12f, secondary = true),
            ))
        }

        val settingsSections = listOf(generalPage, videoPage, gpuPage, controlsPage)
        val settingsTabs = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        val settingsPage = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(12.dp, 8.dp, 6.dp, 0)
            addView(settingsTabs, LinearLayout.LayoutParams(-1, -2).apply { marginEnd = 6.dp })
            addView(ScrollView(context).apply {
                slimScrollBar()
                addView(FrameLayout(context).apply {
                    settingsSections.forEach { section ->
                        addView(section, FrameLayout.LayoutParams(-1, -2))
                    }
                })
            }, LinearLayout.LayoutParams(-1, 0, 1f).apply { topMargin = 8.dp })
            visibility = View.GONE
        }
        val tabNames = listOf(this@MainActivity.tr("Geral"), this@MainActivity.tr("Vídeo"), this@MainActivity.tr("GPU / Turnip"), this@MainActivity.tr("Controles"))
        val tabButtons = tabNames.mapIndexed { index, name ->
            dashboardButton(name) {}
        }
        fun selectSettings(index: Int) {
            settingsTab = index
            settingsSections.forEachIndexed { position, section ->
                section.visibility = if (index == position) View.VISIBLE else View.GONE
            }
            tabButtons.forEachIndexed { position, button ->
                decorateButton(button, index == position)
            }
        }
        tabButtons.forEachIndexed { idx, button ->
            settingsTabs.addView(button, LinearLayout.LayoutParams(0, -2, 1f).apply {
                if (idx < tabButtons.lastIndex) marginEnd = 6.dp
            })
            button.setOnClickListener { selectSettings(idx) }
        }
        selectSettings(settingsTab)

        val pages = FrameLayout(this).apply {
            addView(libraryPage, FrameLayout.LayoutParams(-1, -1))
            addView(settingsPage, FrameLayout.LayoutParams(-1, -1))
        }
        fun selectMain(library: Boolean) {
            librarySelected = library
            libraryPage.visibility = if (library) View.VISIBLE else View.GONE
            settingsPage.visibility = if (library) View.GONE else View.VISIBLE
            scanStatus.visibility = if (library) View.VISIBLE else View.GONE
            decorateButton(libraryNav, library)
            decorateButton(settingsNav, !library)
        }
        libraryNav.setOnClickListener { selectMain(true) }
        settingsNav.setOnClickListener { selectMain(false); selectSettings(settingsTab) }
        selectMain(librarySelected)

        return LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Color.rgb(9, 18, 33))
            // Android 15 enforces edge-to-edge; reserve system bars/cutouts explicitly.
            setOnApplyWindowInsetsListener { view, insets ->
                val bars = insets.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
                view.setPadding(bars.left, bars.top, bars.right, bars.bottom)
                insets
            }
            addView(topBar, LinearLayout.LayoutParams(-1, -2))
            addView(pages, LinearLayout.LayoutParams(-1, 0, 1f))
            addView(footer, LinearLayout.LayoutParams(-1, -2))
        }
    }

    private fun debugLevelViews(): Array<View> {
        val current = DebugSession.config(this).level
        val description = label(tr(current.description), sizeSp = 12f, secondary = true)
        val group = RadioGroup(this).apply {
            DebugLevel.entries.forEach { level ->
                addView(RadioButton(context).apply {
                    id = View.generateViewId()
                    text = this@MainActivity.tr(level.label)
                    tag = level
                    isChecked = level == current
                })
            }
            setOnCheckedChangeListener { _, id ->
                (findViewById<View>(id)?.tag as? DebugLevel)?.let {
                    DebugSession.setLevel(this@MainActivity, it)
                    description.text = this@MainActivity.tr(it.description)
                }
            }
        }
        return arrayOf(group, description)
    }

    /** After a debug session, or on request: the whole report as one zip in the debug folder. */
    private fun saveDebugReport() {
        worker.execute {
            val text = try {
                tr("Debug report saved: %1\$s", DebugSession.export(this).path)
            } catch (e: Exception) {
                Log.e("YasminDebug", "Debug report failed", e)
                tr("Log export failed: %1\$s", e.message ?: e.javaClass.simpleName)
            }
            mainHandler.post { if (!isFinishing && !isDestroyed) showMessage(text) }
        }
    }

    private fun chooseLauncherLanguage() {
        val choices = LauncherLocale.choices
        val selected = choices.indexOfFirst { it.tag == LauncherLocale.current(this) }.coerceAtLeast(0)
        AlertDialog.Builder(this)
            .setTitle(this@MainActivity.tr("Language"))
            .setSingleChoiceItems(choices.map { LauncherLocale.label(this, it) }.toTypedArray(), selected) { dialog, which ->
                val tag = choices[which].tag
                dialog.dismiss()
                if (tag != LauncherLocale.current(this)) {
                    LauncherLocale.select(this, tag)
                    librarySelected = false
                    settingsTab = 0
                    recreate()
                }
            }
            .setNegativeButton(this@MainActivity.tr("Cancelar"), null)
            .show()
    }

    private fun presentationChoice(entry: PresentationOptions.Entry): View =
        PresentationChoiceRow.create(this,entry,entry.choices,
            entry.valid(settings.presentationOption(entry.key,entry.fallback)) ?: entry.fallback) { value ->
            value?.let { settings.setPresentationOption(entry.key,it) }
        }

    private fun dashboardPanel(title: String, subtitle: String, vararg items: View): LinearLayout =
        LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(13.dp, 10.dp, 13.dp, 12.dp)
            background = Surfaces.rounded(Color.rgb(20, 34, 55), 14.dp.toFloat(), 1.dp, Color.rgb(41, 67, 95))
            addView(label(title.uppercase(resources.configuration.locales[0]), 14f, bold = true).apply {
                setTextColor(Color.rgb(115, 210, 250))
            })
            addView(label(subtitle, 12f, secondary = true))
            items.forEach { item ->
                if (item is Button && item !is CompoundButton || item is LinearLayout && item.layoutParams == null)
                    addView(item, LinearLayout.LayoutParams(-1, -2).apply { topMargin = 8.dp })
                else addView(item)
            }
            layoutParams = LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = 10.dp }
        }

    private fun decorateButton(button: Button, selected: Boolean) {
        button.isAllCaps = false
        button.setTextColor(if (selected) Color.rgb(120, 219, 255) else Color.rgb(194, 211, 232))
        button.compoundDrawableTintList = button.textColors
        button.background = Surfaces.pressable(Surfaces.rounded(
            if (selected) Color.rgb(24, 67, 106) else Color.rgb(20, 38, 60), 12.dp.toFloat(), 1.dp,
            if (selected) Color.rgb(53, 133, 188) else Color.rgb(38, 66, 92)))
    }

    private fun dashboardButton(title: String, highlight: Boolean = false, icon: Int = 0, action: () -> Unit): Button =
        Button(this).apply {
            text = title
            textSize = 13f
            minWidth = 0
            minimumWidth = 0
            minHeight = 40.dp
            minimumHeight = 40.dp
            setPadding(12.dp, 0, 12.dp, 0)
            if (icon != 0) {
                val drawable = getDrawable(icon)?.mutate()?.apply { setBounds(0, 0, 16.dp, 16.dp) }
                setCompoundDrawablesRelative(drawable, null, null, null)
                compoundDrawablePadding = 6.dp
            }
            decorateButton(this, highlight)
            setOnClickListener { action() }
        }

    private fun View.slimScrollBar() {
        scrollBarStyle = View.SCROLLBARS_OUTSIDE_OVERLAY
        scrollBarSize = 3.dp
        setPadding(0, 0, 6.dp, 0)
    }

    private fun buildResolutionGroup(): RadioGroup {
        val group = RadioGroup(this).apply { orientation = RadioGroup.HORIZONTAL }
        Resolution.entries.forEach { resolution ->
            group.addView(
                RadioButton(this).apply {
                    id = View.generateViewId()
                    text = this@MainActivity.tr(resolution.label)
                    tag = resolution
                    isChecked = resolution == settings.resolution
                    setPadding(paddingLeft, 0, 24.dp, 0)
                },
            )
        }
        group.setOnCheckedChangeListener { _, checkedId ->
            (group.findViewById<View>(checkedId)?.tag as? Resolution)?.let { settings.resolution = it }
        }
        return group
    }

    private fun buildRenderScaleGroup(): RadioGroup {
        val group = RadioGroup(this).apply { orientation = RadioGroup.VERTICAL }
        RenderScale.entries.forEach { scale ->
            group.addView(
                RadioButton(this).apply {
                    id = View.generateViewId()
                    text = this@MainActivity.tr(scale.label)
                    tag = scale
                    isChecked = scale == settings.renderScale
                },
            )
        }
        group.setOnCheckedChangeListener { _, checkedId ->
            (group.findViewById<View>(checkedId)?.tag as? RenderScale)?.let { settings.renderScale = it }
        }
        return group
    }

    private fun buildShadowScaleGroup(): RadioGroup {
        val group = RadioGroup(this).apply { orientation = RadioGroup.HORIZONTAL }
        ShadowScale.entries.forEach { scale ->
            group.addView(RadioButton(this).apply {
                id = View.generateViewId()
                text = this@MainActivity.tr(scale.label)
                tag = scale
                isChecked = scale == settings.shadowScale
                setPadding(paddingLeft, 0, 24.dp, 0)
            })
        }
        group.setOnCheckedChangeListener { _, checkedId ->
            (group.findViewById<View>(checkedId)?.tag as? ShadowScale)?.let { settings.shadowScale = it }
        }
        return group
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
                .setNegativeButton(tr("Cancelar")) { _, _ -> PkgInstallService.cancel(this) }.show()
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
            .setNegativeButton(tr("Cancelar"), null).show()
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
            .setNegativeButton(tr("Cancelar"), null).show()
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
            AlertDialog.Builder(this).setTitle(tr("Instalar PKG")).setMessage(text).setPositiveButton("OK", null).show()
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
            .setNegativeButton(tr("Cancelar"), null).show()
    }

    private fun renderPkgState(state: PkgState) {
        pkgButton?.text = when (state) {
            is PkgState.Running -> "PKG " + state.progress.percent.let { if (it < 0) "…" else "$it%" }
            else -> tr("Instalar PKG")
        }
        when (state) {
            is PkgState.Idle -> return
            is PkgState.Running -> showMessage(PkgInstallService.progressText(this, state.progress))
            is PkgState.Done -> {
                showMessage(tr("PKG installed: %1\$s", state.title))
                onScanRequested()
            }
            is PkgState.Failed -> {
                val text = tr("PKG installation failed: %1\$s", state.message)
                showMessage(text)
                AlertDialog.Builder(this).setTitle(tr("Instalar PKG")).setMessage(text).setPositiveButton("OK", null).show()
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
        grid.games = (result as? ScanResult.Found)?.games.orEmpty()
        adbGame?.let { wanted ->
            adbGame = null
            val game = grid.games.firstOrNull { it.path == wanted || wanted.equals(it.titleId, ignoreCase = true) }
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
                    scanStatus.text = this@MainActivity.tr("%1\$s game(s) found (%2\$s). Tap to play; hold for settings.", result.games.size, detail)
                }
            }
        }
    }

    private fun launch(game: GameEntry) {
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
                    .show()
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
                    .show()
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
                .putExtra(LaunchArgs.EXTRA_TOUCH_CONTROLS, options.touchControls),
        )
    }

    private fun toggle(text: String, checked: Boolean, onChange: (Boolean) -> Unit) = CheckBox(this).apply {
        this.text = text
        isChecked = checked
        setPadding(0, 0, 12.dp, 0)
        setOnCheckedChangeListener { _, value -> onChange(value) }
    }

    private fun refreshStorageState() {
        val granted = Environment.isExternalStorageManager()
        storageStatus.text = if (granted) {
            this@MainActivity.tr("All-files access: granted")
        } else {
            this@MainActivity.tr("All-files access: not granted. Games live on shared storage, so the launcher needs it.")
        }
        grantButton.visibility = if (granted) View.GONE else View.VISIBLE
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
        message.text = text
        message.visibility = if (text.isEmpty()) View.GONE else View.VISIBLE
    }

    private companion object {
        const val REQUEST_PICK_GAMES_FOLDER = 1
        const val REQUEST_PICK_PKG = 973
        const val REQUEST_NOTIFICATIONS = 974
        const val ADB_LAUNCH = "com.kytyps5.android.debug.AdbLaunch"
        const val REQUEST_EXPORT_LOGS = 4
        const val COVER_DP = 256
    }

    private fun label(
        text: String,
        sizeSp: Float = 14f,
        bold: Boolean = false,
        secondary: Boolean = false,
    ): TextView = TextView(this).apply {
        this.text = text
        textSize = sizeSp
        if (bold) setTypeface(typeface, Typeface.BOLD)
        setTextColor(if (secondary) Surfaces.SECONDARY_TEXT else Color.rgb(237, 245, 255))
        setPadding(0, 4.dp, 0, 4.dp)
    }
}
