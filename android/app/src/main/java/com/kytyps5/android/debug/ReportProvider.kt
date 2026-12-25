package com.kytyps5.android.debug

import android.content.ClipData
import android.content.ContentProvider
import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.database.Cursor
import android.database.MatrixCursor
import android.net.Uri
import android.os.ParcelFileDescriptor
import android.provider.OpenableColumns
import java.io.File
import java.io.FileNotFoundException

/** Hands one report zip to the app picked in the share sheet. Not exported; access is granted per file. */
class ReportProvider : ContentProvider() {
    private fun report(uri: Uri): File {
        val name = uri.lastPathSegment.orEmpty()
        if (!NAME.matches(name)) throw FileNotFoundException(name)
        return File(DebugSession.folder(context!!), name).takeIf { it.isFile } ?: throw FileNotFoundException(name)
    }

    override fun onCreate() = true
    override fun getType(uri: Uri) = "application/zip"

    override fun openFile(uri: Uri, mode: String): ParcelFileDescriptor {
        if (mode != "r") throw SecurityException("read only")
        return ParcelFileDescriptor.open(report(uri), ParcelFileDescriptor.MODE_READ_ONLY)
    }

    override fun query(uri: Uri, projection: Array<String>?, selection: String?, args: Array<String>?, order: String?): Cursor {
        val file = report(uri)
        val columns = projection ?: arrayOf(OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE)
        return MatrixCursor(columns).apply {
            addRow(columns.map {
                when (it) {
                    OpenableColumns.DISPLAY_NAME -> file.name
                    OpenableColumns.SIZE -> file.length()
                    else -> null
                }
            })
        }
    }

    override fun insert(uri: Uri, values: ContentValues?): Uri? = null
    override fun update(uri: Uri, values: ContentValues?, selection: String?, args: Array<String>?) = 0
    override fun delete(uri: Uri, selection: String?, args: Array<String>?) = 0

    companion object {
        val NAME = Regex("YasminS5-diagnostics-[0-9]{8}-[0-9]{6}\\.zip")

        fun shareIntent(context: Context, report: File): Intent {
            val uri = Uri.parse("content://${context.packageName}.reports/${report.name}")
            return Intent.createChooser(Intent(Intent.ACTION_SEND).setType("application/zip")
                .putExtra(Intent.EXTRA_STREAM, uri)
                .putExtra(Intent.EXTRA_SUBJECT, report.name)
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                // The permission of the chooser and its preview comes from the clip.
                .apply { clipData = ClipData.newRawUri(null, uri) }, null)
        }
    }
}
