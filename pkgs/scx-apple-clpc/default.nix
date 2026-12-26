{
  bpftools,
  elfutils,
  lib,
  libbpf,
  llvmPackages,
  stdenv,
  zlib,
}:

stdenv.mkDerivation {
  pname = "scx-apple-clpc";
  version = "0.2.0";

  src = lib.cleanSource ./source;

  nativeBuildInputs = [
    bpftools
    llvmPackages.clang-unwrapped
  ];

  buildInputs = [
    elfutils
    libbpf
    zlib
  ];

  # Avoid Nix hardening flags that break clang -target bpf
  hardeningDisable = [ "all" ];

  buildPhase = ''
    runHook preBuild

    clang -g -O2 -target bpf -D__TARGET_ARCH_arm64 \
      -I${libbpf}/include \
      -c scx_apple_clpc.bpf.c -o scx_apple_clpc.bpf.o

    bpftool gen skeleton scx_apple_clpc.bpf.o > scx_apple_clpc.skel.h

    $CC -O2 -Wall -Wextra -Wno-unused-parameter \
      -I${libbpf}/include \
      scx_apple_clpc.c -o scx_apple_clpc \
      -L${libbpf}/lib -lbpf -lelf -lz

    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    install -Dm0755 scx_apple_clpc "$out/bin/scx_apple_clpc"
    runHook postInstall
  '';

  meta = {
    description = "Apple Silicon (M1-M5) AppleCLPC-grounded sched_ext BPF scheduler";
    license = lib.licenses.gpl2Only;
    mainProgram = "scx_apple_clpc";
    platforms = [ "aarch64-linux" ];
  };
}
