# Run from interactive ash in a fresh scratch directory under the user's home.
set -eu
test "$EDITOR" = vim && test "$VISUAL" = vim || exit 1
case "$TERM" in
    vt100|xterm|xterm-256color|wlterm-256color) ;;
    *) echo "Unexpected terminal $TERM" >&2; exit 1 ;;
esac
test -s "/usr/share/terminfo/${TERM%"${TERM#?}"}/$TERM"
for link in view vimdiff; do
    test "$(readlink /bin/$link)" = vim
done
test "$(readlink /bin/vi)" = busybox
case "$1" in
    prepare)
        set -C
        printf 'old\n' > note.txt
        chmod 644 note.txt
        vim -c 's/old/ready/' -c wq note.txt
        grep -qx ready note.txt
        yes 0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcde | head -c 10485760 > large.txt
        test "$(stat -c %s large.txt)" = 10485760
        echo 'Open vim note.txt and follow docs/qualification/INTERACTIVE_TOOLS.md'
        ;;
    stopped)
        set -- "$HOME"/.vim/swap/*note.txt.swp
        test "$#" = 1 && test "$(stat -c %a "$1")" = 600 || exit 1
        echo 'Swap mode OK. Resume with fg'
        ;;
    verify)
        test "$(stat -c %a "$HOME/.viminfo")" = 600
        test ! -e note.txt~
        test ! -e .note.txt.swp
        printf 'ready 中文\n' | cmp - note.txt
        test "$(stat -c %s large.txt)" = 10485760
        test "$(tail -n 1 large.txt)" = 0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdX
        echo "Vim files OK on $TERM"
        ;;
    *) exit 2 ;;
esac
