# move (ordos/move)

The conductor of the move: `ordos move`, `ordos wait-move`, the move's notice, the order of the
parts, spawning the new build and the stream's frame. Each piece writes and reads its own part of
the hand-over; nothing depends on the move (docs/split/interfaces.md section 4).
