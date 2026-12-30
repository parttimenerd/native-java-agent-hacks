# zsh completion for ./demo.sh
#   source docs/talks/native-agents/demo/demo-completion.zsh      (needs compinit, which most setups load)
#
#   ./demo.sh <TAB>      demo names and the commands (from `demo.sh --list`), plus build / setup

_demo_sh() {
  local -a items
  local cmd=${words[1]}   # the command as typed (./demo.sh or a path to it)
  if (( CURRENT == 2 )); then
    items=(${(f)"$(${~cmd} --list 2>/dev/null)"} 'build:build every agent the talk uses' 'setup:build + check the laptop')
    _describe -t demos 'demo or command' items
  fi
}

# _normal also tries the command's basename, so this covers ./demo.sh and docs/talks/native-agents/demo/demo.sh
compdef _demo_sh demo.sh
