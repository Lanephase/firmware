use std::{env, fs, path::PathBuf};
fn main() {
    println!("cargo:rerun-if-env-changed=LP_SDKCONFIG");
    println!("cargo:rerun-if-env-changed=LP_LAB_BOARD");
    let config = env::var("LP_SDKCONFIG")
        .ok()
        .map(|p| {
            println!("cargo:rerun-if-changed={p}");
            fs::read_to_string(p).expect("read ESP-IDF sdkconfig")
        })
        .unwrap_or_default();
    let value = |name: &str, default: usize| -> usize {
        config
            .lines()
            .find_map(|l| l.strip_prefix(&format!("CONFIG_{name}=")))
            .map(|v| v.parse().expect("numeric Kconfig option"))
            .unwrap_or(default)
    };
    let max_packet = value("LP_MAX_PACKET_BYTES", 2352);
    let rx = value("LP_PACKET_POOL_SIZE", 8);
    let tx = value("LP_TX_POOL_SIZE", 4);
    let freq = value("LP_RX_FREQUENCY_MHZ", 5900);
    let rx_only = config.lines().any(|l| l == "CONFIG_LP_RX_ONLY=y");
    let lab_dcc = env::var("LP_LAB_BOARD").is_ok_and(|board| !board.is_empty());
    let dcc_cca_calibrated = config.lines().any(|l| l == "CONFIG_LP_CCA_CALIBRATED=y");
    let cca_probe_enabled = config.lines().any(|l| l == "CONFIG_LP_CCA_PROBE=y");
    let broadcast = !config
        .lines()
        .any(|l| l == "# CONFIG_LP_BROADCAST_ONLY is not set");
    assert!((512..=4096).contains(&max_packet));
    assert!((4..=64).contains(&rx) && (2..=32).contains(&tx));
    assert!(
        matches!(freq, 5860 | 5870 | 5880 | 5890 | 5900),
        "unsupported ITS-G5 channel center"
    );
    let lab = !config.lines().any(|line| {
        matches!(
            line,
            "CONFIG_SECURE_BOOT=y" | "CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT=y"
        )
    });
    let out = format!("pub const MAX_PACKET: usize = {max_packet};\npub const RX_POOL: usize = {rx};\npub const TX_POOL: usize = {tx};\npub const FREQUENCY: u16 = {freq};\npub const BROADCAST_ONLY: bool = {broadcast};\npub const RX_ONLY: bool = {rx_only};\npub const LAB_CREDENTIALS: bool = {lab};\npub const LAB_DCC: bool = {lab_dcc};\npub const DCC_CCA_CALIBRATED: bool = {dcc_cca_calibrated};\npub const CCA_PROBE_ENABLED: bool = {cca_probe_enabled};\n");
    fs::write(
        PathBuf::from(env::var_os("OUT_DIR").unwrap()).join("config.rs"),
        out,
    )
    .unwrap();
}
