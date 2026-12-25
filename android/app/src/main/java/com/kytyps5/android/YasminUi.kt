package com.kytyps5.android

import android.app.AlertDialog
import android.content.Context
import android.content.res.ColorStateList
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.Drawable
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.InsetDrawable
import android.graphics.drawable.LayerDrawable
import android.graphics.drawable.RippleDrawable
import android.graphics.drawable.StateListDrawable
import android.text.Editable
import android.text.InputType
import android.text.TextUtils
import android.text.TextWatcher
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.view.inputmethod.EditorInfo
import android.widget.AdapterView
import android.widget.ArrayAdapter
import android.widget.Button
import android.widget.EditText
import android.widget.HorizontalScrollView
import android.widget.LinearLayout
import android.widget.Spinner
import android.widget.Switch
import android.widget.TextView

/** The palette of Yasmin-S4; `res/values/colors.xml` holds the same values for themes and drawables. */
object Palette {
    val CANVAS = Color.rgb(13, 35, 28)
    val RAIL = Color.rgb(9, 26, 21)
    val SURFACE = Color.rgb(22, 53, 42)
    val RAISED = Color.rgb(31, 70, 56)
    val LINE = Color.rgb(44, 87, 71)
    val PRIMARY = Color.rgb(247, 244, 230)
    val SECONDARY = Color.rgb(169, 196, 182)
    val ACCENT = Color.rgb(255, 208, 74)
    val ON_ACCENT = Color.rgb(29, 26, 5)
    val DANGER = Color.rgb(255, 156, 136)
    val DANGER_FILL = Color.rgb(179, 57, 43)

    /** Marks what belongs to one game only. */
    val GAME_ACCENT = Color.rgb(255, 154, 92)
    val GAME_SURFACE = Color.rgb(58, 44, 28)
}

/** The controls of the Yasmin-S4 design, built from platform views. */
class YasminUi(private val context: Context) {
    enum class Kind { NORMAL, PRIMARY, TEXT, DANGER, DANGER_TEXT }

    /** A line of text with a switch at its end. */
    class SwitchLine(val view: View, val switch: Switch) {
        var isChecked: Boolean
            get() = switch.isChecked
            set(value) { switch.isChecked = value }
    }

    private val density = context.resources.displayMetrics.density
    private val body: Typeface = context.resources.getFont(R.font.yasmin_body)
    private val strong: Typeface = Typeface.create(body, Typeface.BOLD)
    private val headline: Typeface = context.resources.getFont(R.font.yasmin_heading)

    fun dp(value: Int): Int = (value * density).toInt()

    fun rounded(color: Int, radiusDp: Int, strokeDp: Int = 0, strokeColor: Int = 0) = GradientDrawable().apply {
        cornerRadius = radiusDp * density
        setColor(color)
        if (strokeDp > 0) setStroke(dp(strokeDp), strokeColor)
    }

    private fun pressable(content: Drawable, radiusDp: Int): Drawable = RippleDrawable(
        ColorStateList.valueOf(Color.argb(64, 247, 244, 230)), content, rounded(Color.WHITE, radiusDp))

    /** Background with touch feedback, and a ring that shows the focus of a gamepad or keyboard. */
    fun surface(view: View, color: Int, radiusDp: Int = CONTROL_RADIUS, selected: Boolean = false) {
        val padding = intArrayOf(view.paddingLeft, view.paddingTop, view.paddingRight, view.paddingBottom)
        view.background = pressable(rounded(color, radiusDp), radiusDp)
        view.setPadding(padding[0], padding[1], padding[2], padding[3])
        view.defaultFocusHighlightEnabled = false
        view.foreground = StateListDrawable().apply {
            addState(intArrayOf(android.R.attr.state_focused), rounded(Color.TRANSPARENT, radiusDp, 3, Palette.PRIMARY))
            if (selected) addState(intArrayOf(), rounded(Color.TRANSPARENT, radiusDp, 2, Palette.ACCENT))
        }
    }

    fun text(value: CharSequence, sizeSp: Float = 15f, color: Int = Palette.PRIMARY, bold: Boolean = false) =
        TextView(context).apply {
            text = value
            textSize = sizeSp
            typeface = if (bold) strong else body
            setTextColor(color)
        }

    fun dim(value: CharSequence, color: Int = Palette.SECONDARY) = text(value, 13f, color)

    fun heading(value: CharSequence, sizeSp: Float = 26f) = text(value, sizeSp).apply {
        typeface = headline
        isAccessibilityHeading = true
    }

    fun button(title: CharSequence, kind: Kind = Kind.NORMAL, action: () -> Unit): Button =
        Button(context).apply {
            text = title
            textSize = 15f
            typeface = strong
            isAllCaps = false
            stateListAnimator = null
            minWidth = dp(48)
            minimumWidth = dp(48)
            minHeight = dp(48)
            minimumHeight = dp(48)
            setPadding(dp(16), dp(8), dp(16), dp(8))
            style(this, kind)
            setOnClickListener { action() }
        }

    fun style(button: Button, kind: Kind) {
        surface(button, when (kind) {
            Kind.NORMAL -> Palette.RAISED
            Kind.PRIMARY -> Palette.ACCENT
            Kind.DANGER -> Palette.DANGER_FILL
            Kind.TEXT, Kind.DANGER_TEXT -> Color.TRANSPARENT
        })
        button.setTextColor(when (kind) {
            Kind.PRIMARY -> Palette.ON_ACCENT
            Kind.DANGER_TEXT -> Palette.DANGER
            Kind.TEXT -> Palette.SECONDARY
            else -> Palette.PRIMARY
        })
    }

    fun enable(button: Button, enabled: Boolean) {
        button.isEnabled = enabled
        button.alpha = if (enabled) 1f else 0.45f
    }

    /** Vertical stack whose visible children keep [gapDp] between them. */
    fun column(vararg views: View, gapDp: Int = 10): LinearLayout = LinearLayout(context).apply {
        orientation = LinearLayout.VERTICAL
        showDividers = LinearLayout.SHOW_DIVIDER_MIDDLE
        dividerDrawable = GradientDrawable().apply { setSize(1, dp(gapDp)) }
        views.forEach { add(this, it) }
    }

    /** Adds [view] at full width, unless it brings its own layout parameters. */
    fun add(column: LinearLayout, view: View) {
        if (view.layoutParams == null) column.addView(view, LinearLayout.LayoutParams(-1, -2)) else column.addView(view)
    }

    fun panel(title: String?, vararg views: View, color: Int = Palette.SURFACE): LinearLayout =
        column().apply {
            background = rounded(color, PANEL_RADIUS)
            setPadding(dp(18), dp(16), dp(18), dp(18))
            if (title != null) add(this, heading(title, 19f))
            views.forEach { add(this, it) }
        }

    /** Buttons side by side; they wrap when there is no room. */
    fun flow(vararg views: View, gapDp: Int = 10, alignEnd: Boolean = false) =
        FlowLayout(context, dp(gapDp), alignEnd).apply { views.forEach(::addView) }

    fun header(title: String, vararg actions: View): View = LinearLayout(context).apply {
        gravity = Gravity.CENTER_VERTICAL
        minimumHeight = dp(48)
        addView(heading(title).apply { maxLines = 1 }, LinearLayout.LayoutParams(-2, -2).apply { marginEnd = dp(12) })
        addView(flow(*actions, alignEnd = true), LinearLayout.LayoutParams(0, -2, 1f))
    }

    fun tag(value: CharSequence, accent: Boolean = false) =
        text(value, 13f, if (accent) Palette.ON_ACCENT else Palette.PRIMARY, bold = true).apply {
            background = rounded(if (accent) Palette.ACCENT else Palette.RAISED, 8)
            setPadding(dp(10), dp(4), dp(10), dp(4))
            setSingleLine()
        }

    private fun <T> choices(
        parent: ViewGroup, options: List<Pair<T, String>>, selected: T, radiusDp: Int,
        fill: Int, idle: Int, onSelect: (T) -> Unit,
    ) {
        val buttons = options.map { (_, title) -> button(title) {}.apply { minHeight = dp(44); minimumHeight = dp(44) } }
        fun show(value: T) = options.forEachIndexed { index, option ->
            val on = option.first == value
            surface(buttons[index], if (on) fill else idle, radiusDp)
            buttons[index].setTextColor(if (on) Palette.ON_ACCENT else Palette.PRIMARY)
            buttons[index].isSelected = on
        }
        buttons.forEachIndexed { index, button ->
            button.setOnClickListener {
                show(options[index].first)
                onSelect(options[index].first)
            }
            parent.addView(button)
        }
        show(selected)
    }

    /** A few choices side by side on a dark strip. */
    fun <T> segments(options: List<Pair<T, String>>, selected: T, accent: Int = Palette.ACCENT, onSelect: (T) -> Unit): View =
        FlowLayout(context, dp(4)).apply {
            background = rounded(Palette.RAIL, CONTROL_RADIUS)
            setPadding(dp(4), dp(4), dp(4), dp(4))
            layoutParams = LinearLayout.LayoutParams(-2, -2)
            choices(this, options, selected, 9, accent, Color.TRANSPARENT, onSelect)
        }

    /** Scrolling row of sections. */
    fun sectionTabs(titles: List<String>, selected: Int, onSelect: (Int) -> Unit): HorizontalScrollView =
        HorizontalScrollView(context).apply {
            isHorizontalScrollBarEnabled = false
            val row = LinearLayout(context).apply {
                showDividers = LinearLayout.SHOW_DIVIDER_MIDDLE
                dividerDrawable = GradientDrawable().apply { setSize(dp(8), 1) }
            }
            fun reveal(index: Int) = post {
                row.getChildAt(index)?.let { smoothScrollTo((it.left - dp(40)).coerceAtLeast(0), 0) }
            }
            choices(row, titles.mapIndexed { index, title -> index to title }, selected, CONTROL_RADIUS,
                Palette.PRIMARY, Palette.SURFACE) { index -> reveal(index); onSelect(index) }
            addView(row)
            reveal(selected)
        }

    /** Exclusive rows with a title and an explanation. The returned function selects another row. */
    fun <T> radioRows(options: List<Triple<T, String, String>>, selected: T, onSelect: (T) -> Unit): LinearLayout {
        val column = column()
        val updates = mutableListOf<(T) -> Unit>()
        options.forEach { (value, title, detail) ->
            val dot = View(context)
            val row = LinearLayout(context).apply {
                gravity = Gravity.CENTER_VERTICAL
                minimumHeight = dp(56)
                setPadding(dp(16), dp(8), dp(16), dp(8))
                addView(dot, LinearLayout.LayoutParams(dp(22), dp(22)).apply { marginEnd = dp(14) })
                addView(column(gapDp = 0).apply {
                    add(this, text(title, bold = true))
                    if (detail.isNotEmpty()) add(this, dim(detail))
                }, LinearLayout.LayoutParams(0, -2, 1f))
                contentDescription = listOf(title, detail).filter { it.isNotEmpty() }.joinToString(". ")
                setOnClickListener {
                    updates.forEach { it(value) }
                    onSelect(value)
                }
            }
            updates += { current ->
                val on = current == value
                surface(row, if (on) Palette.RAISED else Palette.SURFACE)
                row.isSelected = on
                val ring = rounded(Color.TRANSPARENT, 11, 2, if (on) Palette.ACCENT else Palette.SECONDARY)
                dot.background = if (!on) ring else
                    LayerDrawable(arrayOf(ring, InsetDrawable(rounded(Palette.ACCENT, 11), dp(5))))
            }
            add(column, row)
        }
        updates.forEach { it(selected) }
        return column
    }

    fun switchLine(title: String, checked: Boolean, help: String = "", onChange: (Boolean) -> Unit = {}): SwitchLine {
        val toggle = Switch(context).apply {
            isChecked = checked
            contentDescription = title
            showText = false
            defaultFocusHighlightEnabled = false
            background = null
            switchMinWidth = dp(52)
            trackDrawable = StateListDrawable().apply {
                fun track(color: Int, stroke: Int) = rounded(color, 16, 2, stroke).apply {
                    setSize(dp(52), dp(32))
                    setPadding(dp(2), 0, dp(2), 0)
                }
                addState(intArrayOf(android.R.attr.state_focused, android.R.attr.state_checked), track(Palette.ACCENT, Palette.PRIMARY))
                addState(intArrayOf(android.R.attr.state_focused), track(Palette.RAIL, Palette.PRIMARY))
                addState(intArrayOf(android.R.attr.state_checked), track(Palette.ACCENT, Palette.ACCENT))
                addState(intArrayOf(), track(Palette.RAIL, Palette.LINE))
            }
            thumbDrawable = StateListDrawable().apply {
                // Not an InsetDrawable: the switch would shrink its track by those insets.
                fun thumb(color: Int, size: Int) = LayerDrawable(arrayOf(rounded(color, 12))).apply {
                    setLayerSize(0, dp(size), dp(size))
                    setLayerInset(0, dp((26 - size) / 2), dp((32 - size) / 2), dp((26 - size) / 2), dp((32 - size) / 2))
                }
                addState(intArrayOf(android.R.attr.state_checked), thumb(Palette.ON_ACCENT, 24))
                addState(intArrayOf(), thumb(Palette.SECONDARY, 18))
            }
            setOnCheckedChangeListener { _, value -> onChange(value) }
        }
        val row = LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            minimumHeight = dp(48)
            addView(column(gapDp = 0).apply {
                add(this, text(title))
                if (help.isNotEmpty()) add(this, dim(help))
            }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginEnd = dp(12) })
            addView(toggle)
            // The text switches too, but only the switch itself takes the focus.
            setOnClickListener { toggle.toggle() }
            isFocusable = false
        }
        return SwitchLine(row, toggle)
    }

    /** Drop-down list; [onChange] only reports real changes. */
    fun picker(labels: List<String>, selected: Int, description: String = "", onChange: (Int) -> Unit = {}): Spinner =
        Spinner(context).apply {
            adapter = object : ArrayAdapter<String>(context, 0, labels) {
                override fun getView(position: Int, convertView: View?, parent: ViewGroup): View =
                    (convertView as? TextView ?: text("").apply {
                        setSingleLine()
                        ellipsize = TextUtils.TruncateAt.END
                        setPadding(dp(14), dp(10), 0, dp(10))
                    }).apply { text = labels[position] }

                override fun getDropDownView(position: Int, convertView: View?, parent: ViewGroup): View =
                    (convertView as? TextView ?: text("").apply {
                        minHeight = dp(48)
                        gravity = Gravity.CENTER_VERTICAL
                        setPadding(dp(14), dp(8), dp(14), dp(8))
                    }).apply {
                        text = labels[position]
                        setTextColor(if (position == selectedItemPosition) Palette.ACCENT else Palette.PRIMARY)
                    }
            }
            defaultFocusHighlightEnabled = false
            if (description.isNotEmpty()) contentDescription = description
            setSelection(selected)
            var current = selected
            onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
                override fun onItemSelected(parent: AdapterView<*>?, view: View?, position: Int, id: Long) {
                    if (position == current) return
                    current = position
                    onChange(position)
                }

                override fun onNothingSelected(parent: AdapterView<*>?) = Unit
            }
        }

    /** One line of plain text; [onChange] gets every edit. */
    fun input(value: String, description: String, onChange: (String) -> Unit): EditText = EditText(context).apply {
        setText(value)
        contentDescription = description
        typeface = body
        textSize = 15f
        setTextColor(Palette.PRIMARY)
        setSingleLine()
        inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
        // The keyboard would otherwise cover a landscape screen with its own editor.
        imeOptions = EditorInfo.IME_ACTION_DONE or EditorInfo.IME_FLAG_NO_EXTRACT_UI
        minHeight = dp(48)
        background = rounded(Palette.RAIL, CONTROL_RADIUS, 1, Palette.LINE)
        setPadding(dp(14), dp(8), dp(14), dp(8))
        addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) = Unit
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) = Unit
            override fun afterTextChanged(s: Editable) = onChange(s.toString())
        })
    }

    /** Name and explanation on the left, the control on the right. */
    fun settingRow(title: String, help: String, control: View): View = LinearLayout(context).apply {
        gravity = Gravity.CENTER_VERTICAL
        minimumHeight = dp(56)
        addView(column(gapDp = 0).apply {
            add(this, text(title, bold = true))
            if (help.isNotEmpty()) add(this, dim(help))
        }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginEnd = dp(16) })
        if (control is Spinner) addView(control, LinearLayout.LayoutParams(0, -2, 1f)) else addView(control)
    }

    companion object {
        const val CONTROL_RADIUS = 12
        const val PANEL_RADIUS = 18

        /** Paints the confirming button of a shown dialog as a dangerous action. */
        fun markDanger(dialog: AlertDialog) = dialog.getButton(AlertDialog.BUTTON_POSITIVE)?.let {
            YasminUi(it.context).style(it, Kind.DANGER)
        }
    }
}

/** Shows the dialog with its message in the app's typeface; the platform layout fixes another one. */
fun AlertDialog.Builder.open(): AlertDialog = show().apply {
    findViewById<TextView>(android.R.id.message)?.typeface = context.resources.getFont(R.font.yasmin_body)
}
