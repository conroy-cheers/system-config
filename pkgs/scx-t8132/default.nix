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
  pname = "scx-t8132";
  version = "0.1.0";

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
      -c scx_t8132.bpf.c -o scx_t8132.bpf.o

    bpftool gen skeleton scx_t8132.bpf.o > scx_t8132.skel.h

    $CC -O2 -Wall -Wextra -Wno-unused-parameter \
      -I${libbpf}/include \
      scx_t8132.c -o scx_t8132 \
      -L${libbpf}/lib -lbpf -lelf -lz

    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    install -Dm0755 scx_t8132 "$out/bin/scx_t8132"
    runHook postInstall
  '';

  meta = {
    description = "Apple Silicon M4 (T8132/J713) AppleCLPC-grounded sched_ext scheduler";
    license = lib.licenses.gpl2Only;
    mainProgram = "scx_t8132";
    platforms = [ "aarch64-linux" ];
  };
}
