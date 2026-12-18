// The index must tokenize exactly like the device, so it uses the device's C code.
fn main() {
    cc::Build::new()
        .file("../../core/src/em_normalize.c")
        .include("../../core/include")
        .opt_level(2)
        .compile("emnormalize");
    println!("cargo:rerun-if-changed=../../core/src/em_normalize.c");
    println!("cargo:rerun-if-changed=../../core/include/em_normalize.h");
}
