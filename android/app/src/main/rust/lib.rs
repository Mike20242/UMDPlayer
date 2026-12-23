//! Pure-Rust `#![no_std]` crate root bundling UMDPlayer's PSP-inspired
//! startup animation, startup chime, and 10-tap easter egg fanfare.

#![no_std]

pub mod psp_compat;
pub mod umd_splash;
pub mod umd_easter_egg;
pub mod umd_credits;

#[panic_handler]
fn panic(_info: &core::panic::PanicInfo) -> ! {
    loop {}
}
