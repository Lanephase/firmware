#![cfg_attr(target_os = "none", no_std)]
#![deny(unsafe_op_in_unsafe_fn)]

pub mod config {
    include!(concat!(env!("OUT_DIR"), "/config.rs"));
}
pub mod dcc;
pub mod pool;
pub mod protocol;

#[cfg(feature = "firmware")]
mod runtime;
#[cfg(feature = "firmware")]
mod tx_timing;

// Keep panic diagnostics bounded and independent of the allocator.
#[cfg(all(not(test), target_os = "none"))]
#[panic_handler]
fn panic(info: &core::panic::PanicInfo<'_>) -> ! {
    use core::fmt::Write;
    struct Buffer([u8; 192], usize);
    impl Write for Buffer {
        fn write_str(&mut self, text: &str) -> core::fmt::Result {
            let count = text.len().min(self.0.len() - self.1 - 1);
            self.0[self.1..self.1 + count].copy_from_slice(&text.as_bytes()[..count]);
            self.1 += count;
            Ok(())
        }
    }
    unsafe extern "C" {
        fn lp_platform_panic(line: u32, message: *const u8) -> !;
    }
    let mut buffer = Buffer([0; 192], 0);
    let _ = write!(buffer, "{info}");
    // SAFETY: this NUL-terminated buffer lives until the non-returning abort.
    unsafe { lp_platform_panic(info.location().map_or(0, |p| p.line()), buffer.0.as_ptr()) }
}
