{ runCommand }:
runCommand "plymouth-gravity" { } ''
  theme=$out/share/plymouth/themes/gravity
  mkdir -p "$theme"
  cp ${./gravity.png} "$theme/gravity.png"
  cp ${./gravity.script} "$theme/gravity.script"
  cat > "$theme/gravity.plymouth" <<THEME
  [Plymouth Theme]
  Name=Gravity
  Description=Gravity boot logo and disk unlock prompt
  ModuleName=script

  [script]
  ImageDir=$theme
  ScriptFile=$theme/gravity.script
  THEME
''
