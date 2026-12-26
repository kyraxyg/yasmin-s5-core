package com.kytyps5.android.library

import android.app.Activity
import com.kytyps5.android.AstroTuning
import com.kytyps5.android.LauncherText
import com.kytyps5.android.open
import com.kytyps5.android.tr
import android.app.AlertDialog
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.view.Gravity
import android.text.InputType
import android.text.TextUtils
import android.view.View
import android.view.ViewGroup
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.FrameLayout
import android.widget.ScrollView
import com.kytyps5.android.GameEntry
import com.kytyps5.android.GameResolutionPolicy
import com.kytyps5.android.LauncherSettings
import com.kytyps5.android.PresentationOptions
import com.kytyps5.android.PresentationChoiceRow
import com.kytyps5.android.hud.HudMode
import com.kytyps5.android.RenderScale
import com.kytyps5.android.ShadowScale
import com.kytyps5.android.Resolution
import com.kytyps5.android.Palette
import com.kytyps5.android.YasminUi
import com.kytyps5.android.input.OverlayProfileStore
import com.kytyps5.android.presets.GamePreset
import com.kytyps5.android.presets.GamePresets

/**
 * Per-game settings: resolution, GPU driver, HUD and touch-controller overrides, the title's
 * shipped config presets (opt-in), and environment variables for Mesa/Turnip (the per-game driver
 * + env editor of Eden, reimplemented; Eden is GPL-3.0 and only its design is reused).
 */
class GameSettingsDialog(
    private val activity: Activity,
    private val settings: LauncherSettings,
    private val layouts: OverlayProfileStore,
    private val presets: GamePresets,
    private val driverLabel: (GameEntry) -> String,
    private val chooseDriver: (GameEntry, () -> Unit) -> Unit,
    private val onSaved: () -> Unit,
) {
    private val ui = YasminUi(activity)
    private val Int.dp: Int get() = ui.dp(this)

    fun show(game: GameEntry) {
        val titleId = presets.titleIdFor(game)
        val isDs = game.titleId.equals("PPSA01341", ignoreCase = true)
        val nativeResolution = GameResolutionPolicy.usesOwnInternalResolution(game.titleId)
        val current = settings.gameSettings(game.path).forTitle(game.titleId)
        val resolution = spinner(listOf(activity.tr("Global (%1\$s)", activity.tr(settings.resolution.label))) + Resolution.entries.map { it.label })
        resolution.setSelection(current.resolution?.let { Resolution.entries.indexOf(it) + 1 } ?: 0)
        val defaultScaleLabel = if (GameResolutionPolicy.usesGuestDefaultScale(game.titleId))
            activity.tr("Nativa (gerenciada pelo jogo)") else activity.tr("Global (%1\$s)", activity.tr(settings.renderScale.label))
        val renderScale = spinner(listOf(defaultScaleLabel) + RenderScale.entries.map { it.label })
        renderScale.setSelection(current.renderScale?.let { RenderScale.entries.indexOf(it) + 1 } ?: 0)
        val shadowScale = spinner(listOf(activity.tr("Global (%1\$s)", activity.tr(settings.shadowScale.label))) + ShadowScale.entries.map { it.label })
        shadowScale.setSelection(current.shadowScale?.let { ShadowScale.entries.indexOf(it) + 1 } ?: 0)
        val hud = triState(activity.tr("HUD de desempenho"), current.hud, settings.hudEnabled)
        val hudMode = spinner(listOf(activity.tr("Global (%1\$s)", activity.tr(settings.hudMode.label))) + HudMode.entries.map { it.label })
        hudMode.setSelection(current.hudMode?.let { HudMode.entries.indexOf(it) + 1 } ?: 0)
        val touch = triState(activity.tr("Controles virtuais"), current.touchControls, settings.touchControlsEnabled)
        val gpuTurbo = triState(activity.tr(GPU_TURBO_LABEL), current.gpuTurbo, settings.gpuTurbo)
        val dsResolution = spinner(listOf(
            activity.tr("Original do jogo"),
            activity.tr("WantsPerf — 900p interno / 1080p apresentação"),
            activity.tr("720p interno experimental"),
        )).apply { setSelection(if (current.demonsSouls720p) 2 else if (current.demonsSouls1080p) 1 else 0) }
        fun patch(title: String, enabled: Boolean, help: String) = ui.switchLine(title, enabled, help)
        val shadows = patch(activity.tr("Desativar sombras"), current.dsNoSpotShadows,
            activity.tr("Reduz a qualidade da iluminação para melhorar o desempenho."))
        val reflectionsWater = patch(activity.tr("Desativar reflexos e água"), current.dsNoSsr,
            activity.tr("Remove reflexos e desativa a simulação e a superfície da água para melhorar o desempenho."))
        val details = patch(activity.tr("Reduzir detalhes e partículas"), current.dsNoParticles,
            activity.tr("Simplifica efeitos e detalhes de objetos distantes."))
        val cameraDown = patch(activity.tr("Câmera otimizada"), current.dsCameraDown,
            activity.tr("Aproxima e inclina a câmera para reduzir a quantidade de cenário renderizado e melhorar o FPS."))
        val env = EditText(activity).apply {
            setText(EnvVars.format(current.envVars))
            hint = "TU_DEBUG=sysmem"
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_MULTI_LINE or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
            minLines = 2
            typeface = Typeface.MONOSPACE
            textSize = 14f
            background = ui.rounded(Palette.RAIL, YasminUi.CONTROL_RADIUS, 1, Palette.LINE)
            setPadding(14.dp, 10.dp, 14.dp, 10.dp)
        }
        val errors = ui.dim("", Palette.DANGER).apply { visibility = View.GONE }
        val presetSwitches = titleId?.let { presets.available(it) }.orEmpty().map { it to presetSwitch(it) }
        // Exclusive alternatives; other game patches remain independent.
        val alternativeIds = when {
            titleId.equals("PPSA02721", ignoreCase = true) -> setOf("shadow50", "shadow25")
            else -> emptySet()
        }
        if (alternativeIds.isNotEmpty()) {
            val alternatives = presetSwitches.filter { it.first.id in alternativeIds }
            alternatives.forEach { (_, toggle) ->
                toggle.switch.setOnCheckedChangeListener { _, enabled ->
                    if (enabled) alternatives.forEach { (_, other) ->
                        if (other !== toggle) other.isChecked = false
                    }
                }
            }
        }
        val driverButton = ui.button(driverLabel(game)) {}
        driverButton.setOnClickListener { chooseDriver(game) { driverButton.text = driverLabel(game) } }
        val overrides=current.presentationOverrides.toMutableMap()
        val names=listOf(activity.tr("Gráficos"),activity.tr("Pós-processamento"),activity.tr("Desempenho"),activity.tr("Controles"),activity.tr("Patches e variáveis"))
        fun presentationRows(group: PresentationOptions.Group): Array<View> =
            PresentationOptions.entries.filter { it.group==group }.map { e ->
                val global=e.valid(settings.presentationOption(e.key,e.fallback)) ?: e.fallback
                val choices=listOf<Pair<String?,String>>(null to activity.tr("Global (%1\$s)", activity.tr(e.label(global))))+e.choices
                PresentationChoiceRow.create(activity,ui,e,choices,e.valid(overrides[e.key])) { value ->
                    if(value==null)overrides.remove(e.key) else overrides[e.key]=value
                }
            }.toTypedArray()
        fun row(title: String, control: View, help: String = "") = ui.settingRow(activity.tr(title), help, control)

        val graphics=ui.panel(null)
        if(isDs) ui.add(graphics,row("Resolução interna do jogo",dsResolution))
        else if(nativeResolution) ui.add(graphics,ui.dim(activity.tr("Resolução interna gerenciada pelo próprio jogo.")))
        else {
            ui.add(graphics,row("Resolução de saída",resolution,
                activity.tr("Few games use this value: the picture always fills your screen. Sharpness comes from the internal resolution below.")))
            ui.add(graphics,row("Resolução interna (Vulkan)",renderScale,
                activity.tr("Referência: 1080p nativo. Outros alvos são escalados proporcionalmente; a saída não muda.")))
        }
        if(!isDs) ui.add(graphics,row("Escala das sombras",shadowScale))
        presentationRows(PresentationOptions.Group.GRAPHICS).forEach { ui.add(graphics,it) }

        val controls=ui.panel(null,hud.first,row("Estilo da HUD",hudMode),touch.first)
        if(layouts.hasGameLayout(game.path)) {
            val restore=ui.button(activity.tr("Restaurar controles deste jogo")) {}
            restore.setOnClickListener { layouts.deleteGameLayout(game.path);restore.visibility=View.GONE }
            ui.add(controls,ui.flow(restore))
        }

        val patches=(if(isDs) listOf(shadows,reflectionsWater,details,cameraDown) else emptyList())+presetSwitches.map { it.second }
        val advanced=ui.column(gapDp=12)
        if(patches.isNotEmpty()) ui.add(advanced,ui.panel(activity.tr("Patches disponíveis"),*patches.map { it.view }.toTypedArray()))
        ui.add(advanced,ui.panel(activity.tr("Variáveis do driver (KEY=VALUE)"),
            ui.dim(activity.tr("Variáveis personalizadas do driver; otimizações internas fixas são gerenciadas pelo emulador.")),
            env,errors,ui.flow(presetsButton(env))))

        var astro=current.astro
        val astroRows=if(!AstroTuning.supports(game.titleId)) emptyArray<View>() else arrayOf<View>(
            row("Plants and grass",ui.segments(listOf(0 to activity.tr("Original do jogo"),1 to activity.tr("Fast"),
                2 to activity.tr("Still")),astro.foliage,Palette.GAME_ACCENT) { astro=astro.copy(foliage=it) },
                activity.tr("Fast looks the same and leaves out work the picture does not need. Still also stops plants from swaying.")),
            row("Texture memory",ui.segments(listOf(0 to activity.tr("Original do jogo"),1 to activity.tr("Reduced"),
                2 to activity.tr("Lowest")),astro.textures,Palette.GAME_ACCENT) { astro=astro.copy(textures=it) },
                activity.tr("Leaves out the finest detail of large textures. Helps when Android closes the game for lack of memory.")),
        )
        val pages=listOf(
            graphics,
            ui.panel(null,*presentationRows(PresentationOptions.Group.POST)),
            ui.panel(null,row("Driver Vulkan",driverButton),gpuTurbo.first,*astroRows,*presentationRows(PresentationOptions.Group.PERFORMANCE)),
            controls,
            advanced,
        )
        val scroll=ScrollView(activity).apply {
            isVerticalScrollBarEnabled=false
            clipToPadding=false
            setPadding(16.dp,0,16.dp,12.dp)
            addView(FrameLayout(activity).apply { pages.forEach { addView(it,FrameLayout.LayoutParams(-1,-2)) } })
        }
        fun open(index: Int) {
            pages.forEachIndexed { i,page -> page.visibility=if(i==index)View.VISIBLE else View.GONE }
            scroll.scrollTo(0,0)
        }
        open(0)
        val tabs=ui.sectionTabs(names,0,::open)
        fun select(index: Int) { ((tabs.getChildAt(0) as ViewGroup).getChildAt(index)).performClick() }
        // The orange strip says that these settings belong to one game.
        val scope=LinearLayout(activity).apply {
            gravity=Gravity.CENTER_VERTICAL
            background=ui.rounded(Palette.GAME_SURFACE,YasminUi.PANEL_RADIUS)
            setPadding(16.dp,8.dp,16.dp,8.dp)
            addView(ui.heading(game.title,20f).apply {
                setSingleLine()
                ellipsize=TextUtils.TruncateAt.END
            },LinearLayout.LayoutParams(0,-2,1f).apply { marginEnd=12.dp })
            addView(ui.dim(activity.tr("Changes apply only to this game · %1\$s", game.titleId.orEmpty()),Palette.GAME_ACCENT)
                .apply { maxWidth=340.dp })
        }
        val root=LinearLayout(activity).apply {
            orientation=LinearLayout.VERTICAL
            setBackgroundColor(Palette.CANVAS)
            addView(ui.column(scope,tabs).apply { setPadding(16.dp,12.dp,16.dp,10.dp) },LinearLayout.LayoutParams(-1,-2))
            addView(scroll,LinearLayout.LayoutParams(-1,0,1f))
        }
        val dialog=AlertDialog.Builder(activity)
            .setView(root)
            .setPositiveButton(activity.tr("Aplicar"),null)
            .setNeutralButton(activity.tr("Restaurar padrões"),null)
            .setNegativeButton(activity.tr("Cancelar"),null)
            .create()
        dialog.setOnShowListener {
            dialog.window?.setBackgroundDrawable(ColorDrawable(Palette.CANVAS))
            dialog.window?.setLayout(ViewGroup.LayoutParams.MATCH_PARENT,ViewGroup.LayoutParams.MATCH_PARENT)
            // Measured in the small window first, the bar would keep cutting off the top of its buttons.
            val bar=dialog.getButton(AlertDialog.BUTTON_POSITIVE).parent as View
            bar.post { bar.requestLayout() }
            dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
                val parsed = EnvVars.parse(env.text.toString())
                if (parsed.errors.isNotEmpty()) {
                    errors.text = activity.tr("Invalid driver variables. Use one KEY=VALUE per line.") + "\n" + parsed.errors.joinToString("\n")
                    errors.visibility = View.VISIBLE
                    select(4)
                    return@setOnClickListener
                }
                val updated = current.copy(
                    resolution = if (nativeResolution) current.resolution else resolution.selectedItemPosition.takeIf { it > 0 }?.let { Resolution.entries[it - 1] },
                    renderScale = if (nativeResolution) null else renderScale.selectedItemPosition.takeIf { it > 0 }?.let { RenderScale.entries[it - 1] },
                    shadowScale = if (isDs) null else shadowScale.selectedItemPosition.takeIf { it > 0 }?.let { ShadowScale.entries[it - 1] },
                    envVars = parsed.vars,
                    presentationOverrides = PresentationOptions.normalize(overrides),
                    astro = astro,
                    hud = hud.second(),
                    hudMode = hudMode.selectedItemPosition.takeIf { it > 0 }?.let { HudMode.entries[it - 1] },
                    touchControls = touch.second(),
                    gpuTurbo = gpuTurbo.second(),
                    demonsSouls1080p = isDs && dsResolution.selectedItemPosition != 0,
                    demonsSouls720p = isDs && dsResolution.selectedItemPosition == 2,
                ).withDsPatchGroups(
                    isDs && shadows.isChecked, isDs && reflectionsWater.isChecked,
                    isDs && details.isChecked, isDs && cameraDown.isChecked,
                ).forTitle(game.titleId)
                settings.setGameSettings(game.path, updated)
                if (titleId != null && presetSwitches.isNotEmpty()) {
                    presets.setEnabled(titleId, presetSwitches.filter { it.second.isChecked }.map { it.first.id }.toSet())
                }
                onSaved()
                dialog.dismiss()
            }
            dialog.getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener {
                settings.setGameSettings(game.path, GameSettings.DEFAULT.forTitle(game.titleId))
                settings.setGameGpuDriverOverride(game.path, null)
                if (titleId != null && presetSwitches.isNotEmpty()) presets.setEnabled(titleId, emptySet())
                onSaved()
                dialog.dismiss()
            }
        }
        dialog.show()
    }

    /** Global / On / Off selector; the second value reads the choice back (null = global). */
    private fun triState(title: String, value: Boolean?, global: Boolean): Pair<View, () -> Boolean?> {
        var chosen = value
        val segments = ui.segments(listOf<Pair<Boolean?, String>>(
            null to activity.tr("Global (%1\$s)", if (global) activity.tr("Ligado") else activity.tr("Desligado")),
            true to activity.tr("Ligado"), false to activity.tr("Desligado"),
        ), value, Palette.GAME_ACCENT) { chosen = it }
        return ui.settingRow(title, "", segments) to { chosen }
    }

    private fun presetSwitch(preset: GamePreset) = ui.switchLine(LauncherText.presetName(activity, preset),
        presets.isEnabled(preset), if (preset.description.isEmpty()) "" else LauncherText.presetDescription(activity, preset))

    private fun presetsButton(env: EditText): View = ui.button(activity.tr("Add preset…")) {
        AlertDialog.Builder(activity)
            .setTitle(activity.tr("Common Turnip / Mesa variables"))
            .setItems(ENV_PRESETS.map { "${it.first}\n  ${activity.tr(it.second)}" }.toTypedArray()) { _, which ->
                val line = ENV_PRESETS[which].first
                val text = env.text.toString().trimEnd()
                env.setText(if (text.isEmpty()) line else "$text\n$line")
            }
            .open()
    }

    private fun spinner(items: List<String>) = ui.picker(items.map { activity.tr(it) }, 0)

    companion object {
        const val GPU_TURBO_LABEL = "Max GPU clock (faster, runs hotter)"

        private val ENV_PRESETS = listOf(
            "TU_DEBUG=sysmem" to "Force sysmem rendering (fixes GMEM corruption / rainbow textures)",
            "TU_DEBUG=gmem" to "Force GMEM (tile) rendering",
            "TU_DEBUG=noubwc" to "Disable UBWC compression",
            "TU_DEBUG=nolrz" to "Disable low-resolution Z",
            "TU_DEBUG=startup" to "Log Turnip startup info to logcat",
            "MESA_VK_WSI_PRESENT_MODE=mailbox" to "Present without vsync waits",
            "MESA_SHADER_CACHE_DISABLE=true" to "Disable Mesa's on-disk shader cache",
        )
    }
}
