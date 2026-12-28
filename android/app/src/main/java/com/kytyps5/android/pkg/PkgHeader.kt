package com.kytyps5.android.pkg

import java.io.File
import java.io.IOException
import java.io.InputStream

/** What a .pkg file is, from its first four bytes. */
enum class PkgKind {
    /** PS5 package ("\x7FFIH"): the only kind the bundled extractor reads. */
    PS5,
    /** PS4 package ("\x7FCNT"): a PS4 game, which this emulator cannot run. */
    PS4,
    /** Anything else, including one part of a split package. */
    UNKNOWN;

    companion object {
        fun of(input: InputStream): PkgKind {
            val magic = ByteArray(4)
            var read = 0
            while (read < magic.size) {
                val n = input.read(magic, read, magic.size - read)
                if (n < 0) return UNKNOWN
                read += n
            }
            if (magic[0] != 0x7F.toByte()) return UNKNOWN
            return when (String(magic, 1, 3, Charsets.ISO_8859_1)) {
                "FIH" -> PS5
                "CNT" -> PS4
                else -> UNKNOWN
            }
        }

        fun of(file: File): PkgKind = try {
            file.inputStream().use(::of)
        } catch (e: IOException) {
            UNKNOWN
        }
    }
}
