package com.example.pkgextractor

/** JNI names exported by the project's PS5 raw extractor. */
object NativeBridge {
    init { System.loadLibrary("ps5extract") }
    /** Writes `<outDir>/app0`. Returns an empty string on success, otherwise the error. */
    external fun extractPs5(pkgPath: String, outDir: String): String?
    /** Makes a running [extractPs5] stop at its next package read. */
    external fun cancelPs5()
    /** Bytes written and total bytes of the current phase (total 0 while reading the package). */
    external fun ps5Done(): Long
    external fun ps5Total(): Long
}
