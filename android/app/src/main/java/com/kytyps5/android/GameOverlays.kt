package com.kytyps5.android

import android.app.Activity
import android.app.AlertDialog
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.os.SystemClock
import android.view.Gravity
import android.view.MotionEvent
import android.widget.ScrollView
import android.view.InputDevice
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView
import android.view.ViewConfiguration
import kotlin.math.abs
import kotlin.math.roundToInt
import com.kytyps5.android.hud.PerformanceHud
import com.kytyps5.android.hud.HudMode
import com.kytyps5.android.hud.HudPlacement
import com.kytyps5.android.input.ControlBox
import com.kytyps5.android.input.OverlayGeometry
import com.kytyps5.android.input.ControllerEditor
import com.kytyps5.android.input.GamepadBridge
import com.kytyps5.android.input.OverlayProfileStore
import com.kytyps5.android.input.SdlPadSink
import com.kytyps5.android.input.TouchControllerView
import java.io.File
import org.libsdl.app.KytyVirtualPad

/**
 * Everything GameActivity draws over the SDL surface: the touch controller, its layout editor, the
 * performance HUD and a small menu button to toggle them. The container itself never consumes
 * touches, so with the controller hidden SDL receives them as before (tap = Cross).
 */
class GameOverlays(
    private val activity: Activity,
    private val gamePath: String?,
    touchControls: Boolean,
    hud: Boolean,
    hudMode: HudMode = HudMode.COMPACT,
    /** Debug sessions only: notes this moment for the report. */
    private val onMark: (() -> Unit)? = null,
) {
    private val density = activity.resources.displayMetrics.density
    private val Int.dp: Int get() = (this * density).toInt()
    private val bridge = GamepadBridge(SdlPadSink)
    private val store = OverlayProfileStore(File(activity.filesDir, OverlayProfileStore.DIRECTORY_NAME))
    private val controller = TouchControllerView(activity) { bridge.update(it) }
    private val editor = ControllerEditor(activity, controller, store, gamePath) {
        menuButton.visibility = View.VISIBLE
        updateHudPosition()
    }
    private val performanceHud = PerformanceHud(activity)
    private var hudWanted = hud
    private var mode = hudMode
    private val menuGesture = EdgeMenuGesture(density)
    private var menuDialog: AlertDialog? = null
    private val hudPrefs = activity.getSharedPreferences("hud_positions_v1", Activity.MODE_PRIVATE)
    private val hudKey = gamePath?.let { OverlayProfileStore.keyFor(it) } ?: "global"
    private var hudAnchor = readHudAnchor()
    private var hudGesture = false
    private var dragStart: HudPlacement.Position? = null
    private var dragAnchor: HudPlacement.Anchor? = null
    private var downRawX = 0f
    private var downRawY = 0f
    private var dragged = false
    private var dragPointerId = -1
    private val dragSlop = ViewConfiguration.get(activity).scaledTouchSlop
    private val hudGap: Int get() = 2.dp.coerceAtLeast(1)
    private fun readHudAnchor(): HudPlacement.Anchor? {
        if (!hudPrefs.contains("${hudKey}.x") || !hudPrefs.contains("${hudKey}.y")) return null
        val x = hudPrefs.getFloat("${hudKey}.x", 0.5f)
        val y = hudPrefs.getFloat("${hudKey}.y", 0f)
        return if (x.isFinite() && y.isFinite()) HudPlacement.Anchor(x,y) else null
    }

    private fun saveHudAnchor() {
        val anchor = hudAnchor
        hudPrefs.edit().apply {
            if (anchor == null) remove("${hudKey}.x").remove("${hudKey}.y")
            else putFloat("${hudKey}.x", anchor.x).putFloat("${hudKey}.y", anchor.y)
        }.apply()
    }
    private val menuButton = TextView(activity).apply {
        text = "⋯"
        textSize = 22f
        gravity = Gravity.CENTER
        setTextColor(Palette.PRIMARY)
        alpha = 0.7f
        background = GradientDrawable().apply {
            shape = GradientDrawable.OVAL
            setColor(Color.argb(150, 9, 26, 21))
        }
        setOnClickListener { showMenu(it) }
    }

    private val contentPulse = ContentPulse(activity)

    val root: View = FrameLayout(activity).apply {
        addView(contentPulse, FrameLayout.LayoutParams(2, 2, Gravity.TOP or Gravity.LEFT))
        addView(controller, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
        addView(performanceHud.view, FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
            ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP or Gravity.LEFT))
        // Draw above the gameplay controller layer; never put the HUD behind it.
        performanceHud.view.elevation = 2.dp.toFloat()
        addView(editor.view, FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP or Gravity.CENTER_HORIZONTAL).apply {
            topMargin = 8.dp
        })
        addView(menuButton, FrameLayout.LayoutParams(40.dp, 40.dp, Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL).apply {
            bottomMargin = 6.dp
        })
    }

    init {
        KytyVirtualPad.install()
        performanceHud.setMode(mode)
        controller.layout = store.load(gamePath).layout
        setControllerVisible(touchControls && !hasPhysicalGamepad())
        performanceHud.view.visibility = if (hudWanted) View.INVISIBLE else View.GONE
        root.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> updateHudPosition() }
        performanceHud.view.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> updateHudPosition() }
        performanceHud.view.setOnTouchListener { v, event -> handleHudDrag(v, event) }
        root.post { updateHudPosition() }
    }

    private fun obstacles(): List<ControlBox> {
        val boxes = if (controller.visibility == View.VISIBLE)
            OverlayGeometry.boxes(controller.layout, root.width.toFloat(), root.height.toFloat())
                .values.map { box ->
                    val scale = 1f + 2f * OverlayGeometry.HIT_SLOP
                    ControlBox(box.centerX, box.centerY, box.width * scale, box.height * scale)
                }.toMutableList()
        else mutableListOf()
        if (menuButton.visibility == View.VISIBLE) boxes += ControlBox(
            root.width / 2f, root.height - 26.dp.toFloat(), 40.dp.toFloat(), 40.dp.toFloat())
        return boxes
    }

    private fun updateHudPosition(preferred: HudPlacement.Position? = null) {
        val hudView = performanceHud.view
        if (!hudWanted) { hudView.visibility = View.GONE; return }
        if (editor.isOpen || root.width <= 0 || root.height <= 0) {
            hudView.visibility = View.INVISIBLE
            return
        }
        val target = preferred ?: hudAnchor?.position(root.width, root.height,
            hudView.measuredWidth, hudView.measuredHeight, hudGap)
        val position = HudPlacement.find(root.width, root.height, hudView.measuredWidth,
            hudView.measuredHeight, obstacles(), hudGap, target)
        if (position == null) { hudView.visibility = View.INVISIBLE; return }
        // Translation leaves the wrap-content measurement independent of the chosen
        // position. Updating margins would shrink the HUD and trigger layout churn.
        hudView.translationX = position.x.toFloat()
        hudView.translationY = position.y.toFloat()
        hudView.visibility = View.VISIBLE
    }

    private fun handleHudDrag(view: View, event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                dragPointerId = event.getPointerId(event.actionIndex)
                dragStart = HudPlacement.Position(view.translationX.roundToInt(), view.translationY.roundToInt())
                dragAnchor = hudAnchor
                downRawX = event.rawX
                downRawY = event.rawY
                dragged = false
                view.parent?.requestDisallowInterceptTouchEvent(true)
                return true
            }
            MotionEvent.ACTION_MOVE -> {
                val start = dragStart ?: return false
                val index = event.findPointerIndex(dragPointerId)
                if (index < 0) return true
                val dx = event.getRawX(index) - downRawX
                val dy = event.getRawY(index) - downRawY
                if (dragged || abs(dx) > dragSlop || abs(dy) > dragSlop) {
                    dragged = true
                    updateHudPosition(HudPlacement.Position(start.x + dx.roundToInt(), start.y + dy.roundToInt()))
                    // Record the accepted safe position, not an obstructed destination.
                    hudAnchor = HudPlacement.Anchor.from(
                        HudPlacement.Position(view.translationX.roundToInt(), view.translationY.roundToInt()),
                        root.width, root.height, view.measuredWidth, view.measuredHeight, hudGap)
                }
                return true
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> {
                if (event.getPointerId(event.actionIndex) != dragPointerId) return true
                if (dragged) saveHudAnchor() else view.performClick()
                dragPointerId = -1
                dragStart = null
                view.parent?.requestDisallowInterceptTouchEvent(false)
                return true
            }
            MotionEvent.ACTION_CANCEL -> {
                hudAnchor = dragAnchor
                dragPointerId = -1
                dragStart = null
                view.parent?.requestDisallowInterceptTouchEvent(false)
                updateHudPosition()
                return true
            }
        }
        return dragStart != null
    }

    fun onResume() {
        if (hudWanted) performanceHud.start()
    }

    fun onPause() {
        controller.releaseAll()
        performanceHud.stop()
    }

    fun onTitle(title: CharSequence?) {
        performanceHud.onTitle(title)
        contentPulse.onStatus(title, SystemClock.uptimeMillis())
    }

    private fun setControllerVisible(visible: Boolean) {
        controller.releaseAll()
        controller.visibility = if (visible) View.VISIBLE else View.GONE
        // Once SDL knows the virtual pad it stays connected; hiding only stops input.
        if (visible) KytyVirtualPad.setWanted(true)
        root.post { updateHudPosition() }
    }

    private fun setHudVisible(visible: Boolean) {
        hudWanted = visible
        performanceHud.view.visibility = if (visible) View.INVISIBLE else View.GONE
        if (visible) performanceHud.start() else performanceHud.stop()
        root.post { updateHudPosition() }
    }

    fun consumeMenuSwipe(event: MotionEvent): Boolean {
        if (event.actionMasked == MotionEvent.ACTION_DOWN) {
            val hudView = performanceHud.view
            val location = IntArray(2)
            hudView.getLocationOnScreen(location)
            hudGesture = hudView.visibility == View.VISIBLE &&
                event.rawX >= location[0] && event.rawX < location[0] + hudView.width &&
                event.rawY >= location[1] && event.rawY < location[1] + hudView.height
            if (hudGesture) menuGesture.cancel()
        }
        if (hudGesture) {
            if (event.actionMasked == MotionEvent.ACTION_UP || event.actionMasked == MotionEvent.ACTION_CANCEL)
                hudGesture = false
            return false
        }
        if (event.pointerCount > 1) { menuGesture.cancel(); return false }
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> menuGesture.begin(event.x, event.y, root.width)
            MotionEvent.ACTION_MOVE -> if (menuGesture.move(event.x, event.y)) {
                controller.releaseAll()
                showMenu(menuButton)
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                val consumed = menuGesture.consumed
                menuGesture.cancel()
                return consumed
            }
        }
        return menuGesture.consumed
    }

    private fun showMenu(anchor: View) {
        if (menuDialog?.isShowing == true) return
        controller.releaseAll()
        val ui = YasminUi(activity)
        lateinit var dialog: AlertDialog
        val sheet = ui.column(
            ui.heading(activity.tr("Game menu"), 22f),
            // Both ways out of the menu are visible without scrolling.
            LinearLayout(activity).apply {
                addView(ui.button(activity.tr("Retomar jogo"), YasminUi.Kind.PRIMARY) { dialog.dismiss() },
                    LinearLayout.LayoutParams(0, -2, 1f).apply { marginEnd = 10.dp })
                addView(ui.button(activity.tr("Exit game"), YasminUi.Kind.DANGER_TEXT) {
                    dialog.dismiss()
                    confirmExit()
                })
            },
            ui.switchLine(activity.tr("Performance HUD"), hudWanted) { setHudVisible(it) }.view,
            ui.switchLine(activity.tr("Controles virtuais"), controller.visibility == View.VISIBLE) { setControllerVisible(it) }.view,
            ui.settingRow(activity.tr("Estilo da HUD"), "", ui.segments(HudMode.entries.map { it to activity.tr(it.label) }, mode) {
                mode = it
                performanceHud.setMode(it)
                LauncherSettings(activity).hudMode = it
                root.post { updateHudPosition() }
            }),
            ui.flow(
                *listOfNotNull(onMark?.let { mark ->
                    ui.button(activity.tr("Mark this moment")) {
                        dialog.dismiss()
                        // Once the menu is gone from the screen.
                        root.postDelayed({ mark() }, 300)
                    }
                }).toTypedArray(),
                ui.button(activity.tr("Edit touch controls")) {
                    setControllerVisible(true)
                    menuButton.visibility = View.GONE
                    editor.open()
                    updateHudPosition()
                    dialog.dismiss()
                },
                ui.button(activity.tr("Restaurar posição da HUD")) {
                    hudAnchor = null
                    saveHudAnchor()
                    updateHudPosition()
                    dialog.dismiss()
                },
            ),
            gapDp = 8,
        ).apply { setPadding(22.dp, 20.dp, 22.dp, 20.dp) }
        val scroll = ScrollView(activity).apply {
            background = ui.rounded(Palette.SURFACE, YasminUi.PANEL_RADIUS, 1, Palette.LINE)
            clipToOutline = true
            isVerticalScrollBarEnabled = false
            addView(sheet, ViewGroup.LayoutParams(-1, -2))
        }
        dialog = AlertDialog.Builder(activity).setView(scroll).create()
        menuDialog = dialog
        dialog.setOnDismissListener { menuDialog = null; controller.releaseAll() }
        dialog.show()
        dialog.window?.apply {
            setBackgroundDrawableResource(android.R.color.transparent)
            setLayout(minOf(520.dp, (activity.resources.displayMetrics.widthPixels * 0.9f).toInt()),
                ViewGroup.LayoutParams.WRAP_CONTENT)
        }
    }

    private fun confirmExit() {
        val confirm = AlertDialog.Builder(activity)
            .setTitle(activity.tr("Exit game?"))
            .setMessage(activity.tr("Close the game and return to the library? Unsaved progress may be lost."))
            .setNegativeButton(activity.tr("Cancel"), null)
            .setPositiveButton(activity.tr("Exit game")) { _, _ ->
                controller.releaseAll()
                performanceHud.stop()
                activity.finish()
            }
            .open()
        YasminUi.markDanger(confirm)
    }

    /** A real controller makes the touch overlay redundant; it can still be shown from the menu. */
    private fun hasPhysicalGamepad(): Boolean = InputDevice.getDeviceIds().any { id ->
        val device = InputDevice.getDevice(id) ?: return@any false
        !device.isVirtual && device.supportsSource(InputDevice.SOURCE_GAMEPAD)
    }

    private companion object {
        const val MENU_CONTROLS = 1
        const val MENU_EDIT = 2
        const val MENU_HUD = 3
        const val MENU_EXIT = 4
    }
}
