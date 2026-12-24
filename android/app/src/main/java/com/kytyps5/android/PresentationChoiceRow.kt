package com.kytyps5.android

import android.app.Activity
import android.view.View

/** One presentation option: its name and explanation with a drop-down list. */
object PresentationChoiceRow {
    fun create(
        activity: Activity, ui: YasminUi, entry: PresentationOptions.Entry,
        choices: List<Pair<String?, String>>, selectedValue: String?, onChange: (String?) -> Unit,
    ): View = ui.settingRow(activity.tr(entry.title), activity.tr(entry.description),
        ui.picker(choices.map { activity.tr(it.second) }, choices.indexOfFirst { it.first == selectedValue }.coerceAtLeast(0),
            activity.tr(entry.title)) { onChange(choices[it].first) })
}
