# Sourced by the unprivileged --edit-* replay after the form has focus.
case "$1" in
    escape)
        key Escape
        sleep .25
        check '0 2 ready'
        marker 6a31b9 100
        echo 'Escape reached the form, value intact'
        ;;
    cut)
        key End
        key ctrl+a
        key ctrl+x
        marker e1aa37 100
        echo 'Select all and cut emptied the field'
        key ctrl+z
        marker 1864b3 100
        echo 'Undo restored the selection'
        key ctrl+a
        key Delete
        marker e1aa37 100
        key ctrl+v
        marker 1864b3 100
        echo 'Desktop clipboard restored the cut text'
        ;;
    *) exit 2 ;;
esac
