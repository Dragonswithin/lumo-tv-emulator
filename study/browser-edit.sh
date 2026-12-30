# Sourced by the unprivileged --edit-* replay after the form has focus.
case "$1" in
    escape)
        key Escape
        sleep .25
        check '0 2 ready'
        marker 6a31b9 100
        echo 'Escape reached the form, value intact'
        ;;
    *) exit 2 ;;
esac
