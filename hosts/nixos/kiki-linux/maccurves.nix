{ fetchurl, libinput }:
libinput.overrideAttrs (old: {
  patches = (old.patches or [ ]) ++ [
    (fetchurl {
      url = "https://raw.githubusercontent.com/NayamAmarshe/maccurves/24270f952aca3faf7e8906680bda348453629ec2/patches/libinput-macos-touchpad-accel.patch";
      hash = "sha256-aq/4GaDlcAOaofqdXr7JXj//gEqLRjdkdc2Fy6xojYk=";
    })
    ./three-finger-swipe.patch
  ];
})
