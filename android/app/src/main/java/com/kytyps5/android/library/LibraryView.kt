package com.kytyps5.android.library

import android.content.Context
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.text.TextUtils
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import com.kytyps5.android.BackdropLayout
import com.kytyps5.android.CardGrid
import com.kytyps5.android.GameEntry
import com.kytyps5.android.GameLibrary
import com.kytyps5.android.Palette
import com.kytyps5.android.ShaderPreparation
import com.kytyps5.android.SquareLayout
import com.kytyps5.android.YasminUi
import com.kytyps5.android.tr

/**
 * The library page: the selected game with its actions on top, all games as cards below. A tap
 * selects a card; with a gamepad the focus selects it and the button starts it.
 */
class LibraryView(
    private val context: Context,
    private val ui: YasminUi,
    private val covers: CoverLoader,
    private val driverText: (GameEntry) -> String,
    private val onPlay: (GameEntry) -> Unit,
    private val onSettings: (GameEntry) -> Unit,
    private val onDriver: (GameEntry) -> Unit,
    private val onPrepareShaders: (GameEntry) -> Unit,
    private val onSelected: (GameEntry) -> Unit,
    /** Stays above everything else, e.g. a running installation. */
    top: View,
    /** Title row and status under the selected game. */
    private val header: View,
    status: View,
    /** Shown in place of the games when there are none. */
    private val empty: View,
) {
    private class Card(val view: View, val game: GameEntry)

    private val cover = SquareLayout(context)
    private val backdrop = ImageView(context).apply {
        scaleType = ImageView.ScaleType.CENTER_CROP
        alpha = 0.55f
    }
    private val scrim = View(context).apply {
        background = GradientDrawable(GradientDrawable.Orientation.LEFT_RIGHT,
            intArrayOf(Color.argb(235, 13, 35, 28), Color.argb(90, 13, 35, 28)))
    }
    private val title = ui.heading("").apply {
        maxLines = 2
        ellipsize = TextUtils.TruncateAt.END
    }
    private val titleId = ui.tag("")
    private val kind = ui.tag("PS5")
    private val driver: Button = ui.button("") { selected?.let(onDriver) }.apply {
        maxWidth = ui.dp(280)
        setSingleLine()
        ellipsize = TextUtils.TruncateAt.END
    }
    private val prepareShaders: Button = ui.button(context.tr("Prepare shaders")) { selected?.let(onPrepareShaders) }
    private val hero: View = BackdropLayout(context).apply {
        background = ui.rounded(Palette.SURFACE, YasminUi.PANEL_RADIUS)
        clipToOutline = true
        addView(backdrop)
        addView(scrim)
        addView(LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            setPadding(ui.dp(16), ui.dp(16), ui.dp(16), ui.dp(16))
            addView(cover, LinearLayout.LayoutParams(ui.dp(128), -2).apply { marginEnd = ui.dp(18) })
            addView(ui.column(
                title,
                ui.flow(kind, titleId, gapDp = 8),
                ui.flow(
                    ui.button(context.tr("▶ Jogar"), YasminUi.Kind.PRIMARY) { selected?.let(onPlay) }
                        .apply { minWidth = ui.dp(130) },
                    ui.button(context.tr("Configurações do jogo")) { selected?.let(onSettings) },
                    prepareShaders,
                    driver,
                ),
            ), LinearLayout.LayoutParams(0, -2, 1f))
        })
    }
    private val grid = CardGrid(context, ui.dp(140), ui.dp(12))
    private var cards: List<Card> = emptyList()

    var selected: GameEntry? = null
        private set

    val view: ScrollView = ScrollView(context).apply {
        isVerticalScrollBarEnabled = false
        clipToPadding = false
        setPadding(ui.dp(16), ui.dp(14), ui.dp(16), ui.dp(14))
        addView(ui.column(top, hero, header, status, empty, grid, gapDp = 12))
    }

    init {
        hero.visibility = View.GONE
        empty.visibility = View.GONE
        grid.visibility = View.GONE
    }

    var games: List<GameEntry> = emptyList()
        private set

    /** Keeps the selection when its game is still there, else selects [preferred] or the first game. */
    fun show(found: List<GameEntry>, preferred: String?) {
        if (found != games) {
            games = found
            grid.removeAllViews()
            cards = found.map { Card(createCard(it), it) }
            cards.forEach { grid.addView(it.view) }
        }
        empty.visibility = if (found.isEmpty()) View.VISIBLE else View.GONE
        header.visibility = if (found.isEmpty()) View.GONE else View.VISIBLE
        grid.visibility = if (found.isEmpty()) View.GONE else View.VISIBLE
        val wanted = selected?.path ?: preferred
        select(found.firstOrNull { it.path == wanted } ?: found.firstOrNull())
    }

    /** The driver choice of the selected game may have changed. */
    fun refreshDriver() {
        selected?.let { driver.text = driverText(it) }
    }

    private fun select(game: GameEntry?) {
        val changed = game != selected
        selected = game
        hero.visibility = if (game == null) View.GONE else View.VISIBLE
        if (game == null) return
        refreshDriver()
        // Also after a scan that rebuilt the cards around the same selection.
        cards.forEach { card -> outline(card, card.game == game) }
        if (!changed) return
        title.text = game.title
        titleId.text = game.titleId.orEmpty()
        titleId.visibility = if (game.titleId == null) View.GONE else View.VISIBLE
        prepareShaders.visibility = if (ShaderPreparation.supports(game.titleId)) View.VISIBLE else View.GONE
        kind.text = if (game.folder.isFile) GameLibrary.imageLabel(game.folder) else "PS5"
        fillCover(cover, game, 40f)
        scrim.visibility = View.VISIBLE
        covers.load(game.banner, backdrop) { scrim.visibility = View.GONE }
        onSelected(game)
    }

    private fun outline(card: Card, on: Boolean) {
        ui.surface(card.view, Palette.SURFACE, selected = on)
        card.view.isSelected = on
    }

    private fun fillCover(target: FrameLayout, game: GameEntry, letterSp: Float) {
        target.removeAllViews()
        target.background = ui.rounded(Palette.RAISED, YasminUi.CONTROL_RADIUS)
        target.clipToOutline = true
        val letter = ui.heading(game.title.take(1).uppercase(context.resources.configuration.locales[0]), letterSp).apply {
            gravity = Gravity.CENTER
            setTextColor(Palette.SECONDARY)
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
            visibility = View.GONE
        }
        val image = ImageView(context).apply { scaleType = ImageView.ScaleType.CENTER_CROP }
        target.addView(letter, FrameLayout.LayoutParams(-1, -1))
        target.addView(image, FrameLayout.LayoutParams(-1, -1))
        covers.load(game.icon ?: game.banner, image) { letter.visibility = View.VISIBLE }
    }

    private fun createCard(game: GameEntry): View {
        val art = SquareLayout(context)
        fillCover(art, game, 30f)
        val name: TextView = ui.text(game.title, 13f, bold = true).apply {
            minLines = 2
            maxLines = 2
            ellipsize = TextUtils.TruncateAt.END
        }
        return ui.column(art, name, gapDp = 6).apply {
            setPadding(ui.dp(8), ui.dp(8), ui.dp(8), ui.dp(8))
            layoutParams = ViewGroup.LayoutParams(-1, -2)
            ui.surface(this, Palette.SURFACE)
            contentDescription = listOfNotNull(game.title, game.titleId).joinToString(" · ")
            isFocusable = true
            setOnFocusChangeListener { _, focused -> if (focused && !isInTouchMode) select(game) }
            setOnClickListener {
                // With a gamepad the focus has already selected the game.
                if (!isInTouchMode) onPlay(game) else {
                    select(game)
                    this@LibraryView.view.smoothScrollTo(0, 0)
                }
            }
            setOnLongClickListener { onSettings(game); true }
        }
    }
}
