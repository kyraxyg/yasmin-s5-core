#!/usr/bin/env python3
"""Expose the PS5 extractor's byte progress to Kotlin (ps5Done / ps5Total).

Runs after the pinned integration patches, on the generated src/lib.rs and src/status.rs.
Modifies the GPL-3.0-or-later extractor library only; the emulator core never links it.
"""
from pathlib import Path
import sys

rust = Path(sys.argv[1])


def swap(path, old, new):
    text = path.read_text()
    if text.count(old) != 1:
        raise RuntimeError(f"Anchor changed: {path}: {old[:80]!r}")
    path.write_text(text.replace(old, new, 1))


status = rust / "src/status.rs"
swap(status, "static LIVE: AtomicBool = AtomicBool::new(false);\n",
     "static LIVE: AtomicBool = AtomicBool::new(false);\n\n"
     "/// Byte counters of the current phase, for the Android launcher.\n"
     "pub static PROGRESS_DONE: AtomicU64 = AtomicU64::new(0);\n"
     "pub static PROGRESS_TOTAL: AtomicU64 = AtomicU64::new(0);\n")
swap(status, "        s.total.store(bytes, Ordering::Relaxed);\n        s.done.store(0, Ordering::Relaxed);\n",
     "        s.total.store(bytes, Ordering::Relaxed);\n        s.done.store(0, Ordering::Relaxed);\n"
     "        PROGRESS_DONE.store(0, Ordering::Relaxed);\n        PROGRESS_TOTAL.store(bytes, Ordering::Relaxed);\n")
swap(status, "        self.shared.done.fetch_add(bytes, Ordering::Relaxed);\n",
     "        self.shared.done.fetch_add(bytes, Ordering::Relaxed);\n"
     "        PROGRESS_DONE.fetch_add(bytes, Ordering::Relaxed);\n")

lib = rust / "src/lib.rs"
swap(lib, "    PS5_CANCEL.store(false, Ordering::Relaxed);\n",
     "    PS5_CANCEL.store(false, Ordering::Relaxed);\n"
     "    status::PROGRESS_DONE.store(0, Ordering::Relaxed);\n"
     "    status::PROGRESS_TOTAL.store(0, Ordering::Relaxed);\n")
lib.write_text(lib.read_text() + '''
#[unsafe(no_mangle)]
pub extern "system" fn Java_com_example_pkgextractor_NativeBridge_ps5Done(
    _env: jni::JNIEnv, _this: jni::objects::JObject,
) -> jni::sys::jlong {
    status::PROGRESS_DONE.load(Ordering::Relaxed) as jni::sys::jlong
}

#[unsafe(no_mangle)]
pub extern "system" fn Java_com_example_pkgextractor_NativeBridge_ps5Total(
    _env: jni::JNIEnv, _this: jni::objects::JObject,
) -> jni::sys::jlong {
    status::PROGRESS_TOTAL.load(Ordering::Relaxed) as jni::sys::jlong
}

#[cfg(test)]
mod progress_tests {
    use super::*;

    #[test]
    fn launcher_progress_follows_the_current_phase() {
        let status = Status::new(false, 2, Instant::now());
        status.phase(Phase::Copying, 100, 2);
        status.advance(30);
        status.advance(12);
        assert_eq!(status::PROGRESS_TOTAL.load(Ordering::Relaxed), 100);
        assert_eq!(status::PROGRESS_DONE.load(Ordering::Relaxed), 42);
        status.finish();
    }
}
''')
print("PS5 extractor progress counters installed")
