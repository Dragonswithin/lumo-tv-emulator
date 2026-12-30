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
    limit)
        key 3
        marker 6a31b9 100
        key ctrl+c
        sleep 1
        key Delete
        marker e1aa37 100
        key ctrl+v
        marker 1864b3 100
        echo '65536 UTF-8 bytes round-tripped'
        key 4
        marker 7c318a 100
        key ctrl+x
        sleep .8
        marker 7c318a 100
        grep -Fxq 'Selection too long to copy' "$HOME/browser-log"
        echo '65537 bytes refused without deleting the selection'
        ;;
    click)
        key 5
        marker 6a31b9 100
        wayprobe click 640 398
        sleep .8
        marker 6a31b9 100
        echo 'One click left the word unselected'
        wayprobe double-click 640 398
        marker 1864b3 100
        echo 'Double click selected the complete word'
        ;;
    keys)
        key 6
        marker 6a31b9 100
        key shift+Tab
        marker e1aa37 100
        echo 'Shift+Tab focused the previous field'
        key first:shift+a
        marker 1864b3 100
        echo 'Shift released first, uppercase A released'
        key b+ctrl+l
        marker 7c318a 100
        echo 'Address focus released the letter still held by the page'
        ;;
    *) exit 2 ;;
esac
