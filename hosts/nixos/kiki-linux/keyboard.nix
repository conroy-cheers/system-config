{ lib, ... }:
let
  gallium = import ../../../modules/common/gallium-v1.nix;
  # USB HID keyboard page, as reported by the internal Apple MTP keyboard.
  letters = lib.stringToCharacters "abcdefghijklmnopqrstuvwxyz";
  usages =
    lib.listToAttrs (
      lib.imap0 (i: name: lib.nameValuePair name (lib.toLower (lib.toHexString (4 + i)))) letters
    )
    // {
      semicolon = "33";
      quote = "34";
      comma = "36";
      period = "37";
      slash = "38";
    };
  evdevNames = {
    quote = "apostrophe";
    period = "dot";
  };
  remap =
    from: to: " KEYBOARD_KEY_700${lib.fixedWidthString 2 "0" usages.${from}}=${evdevNames.${to} or to}";
in
{
  # The MTP trackpad shares the keyboard's bus and product IDs. Require
  # EV_LED (hex 11) in the event list before the key bitmap starts.
  services.udev.extraHwdb = ''
    evdev:input:b0019v05ACp035B*-e*,11,*k*
    ${lib.concatStringsSep "\n" (lib.mapAttrsToList remap gallium)}
  '';

  # hid-apple sends KEY_SLEEP for the crescent key. Hyprland owns Focus.
  services.logind.settings.Login.HandleSuspendKey = "ignore";
}
