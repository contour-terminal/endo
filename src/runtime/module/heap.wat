;; SPDX-License-Identifier: Apache-2.0
;;
;; Objects in linear memory with a count of their users, for the engine that has no garbage collector; see
;; docs/superpowers/plans/2026-12-26-ownership-stage-e.md.
;;
;; A value is the address of an object, which is a multiple of 8, or a number below 256: a constant without an object,
;; such as an empty list. An object:
;;
;;   0          how many users it has. Of one without: the next one that waits to be freed, or that is free
;;   4          bits 0 to 7: how many slots it has; 255 if it is a block of its own, for bytes; 254 if it is a cell of
;;              `make_cell`: slot 0, and then the cells before and behind it in the list of all of them
;;              bits 8 to 23: which of its first 16 slots hold values, the first slot in the lowest bit
;;              bits 24 to 31: free for whoever makes it, such as for the case of a union
;;   8 + 8 * i  slot i
;;
;; An object that loses its last user only goes into a list. Each `make` frees two of those, so even the end of a very
;; long list never stops the program for long, and the list needs no memory of its own.
;;
;; Each thread has an instance of this module, with objects of its own. Its pieces of memory come from memory.wat.
;;
;; Between two changes that belong together, nothing is called: a call can fail because the stack is full. Then an object
;; can be lost, but none is used twice.
(module
  (import "memory" "memory" (memory 1 65536 shared))
  (import "memory" "take" (func $take (param i32) (result i32)))
  (import "memory" "give" (func $give (param i32)))
  (import "memory" "room" (func $room (param i32) (result i32)))

  (global $heads (mut i32) (i32.const 0))  ;; 256 words: the first free object of each number of slots
  (global $top (mut i32) (i32.const 0))    ;; what was never used of the newest piece
  (global $end (mut i32) (i32.const 0))    ;; its end
  (global $dead (mut i32) (i32.const 0))   ;; the first object that waits to be freed
  ;; How many objects there are, with those that wait. For tests.
  (global $objects (export "objects") (mut i32) (i32.const 0))
  (global $cells (mut i32) (i32.const 0))  ;; the newest object of `make_cell`
  ;; `make_cell` looks for circles when there are twice as many objects or cells as last time, but not below this number.
  ;; Tests change it.
  (global $least (export "least") (mut i32) (i32.const 8192))
  (global $cell_count (export "cells") (mut i32) (i32.const 0))
  (global $cell_limit (mut i32) (i32.const 8192))
  ;; With how many objects it is next.
  (global $limit (export "limit") (mut i32) (i32.const 8192))
  ;; If not 0, freed slots are filled, so that a value that is used after its end is noticed. For tests.
  (global $fills (export "fills") (mut i32) (i32.const 0))

  ;; Frees the first object that waits. Its values each lose a user.
  (func $free
    (local $object i32) (local $info i32) (local $values i32) (local $slot i32) (local $value i32) (local $users i32)
    (local $rest i32) (local $last i32)
    (local.set $object (global.get $dead))
    (local.set $rest (i32.load (local.get $object)))
    (local.set $info (i32.load offset=4 (local.get $object)))
    (local.set $values (i32.and (i32.shr_u (local.get $info) (i32.const 8)) (i32.const 0xffff)))
    (local.set $slot (local.get $object))
    (block $done
      (loop $next
        (br_if $done (i32.eqz (local.get $values)))
        (if (i32.and (local.get $values) (i32.const 1))
          (then
            (local.set $value (i32.load offset=8 (local.get $slot)))
            (if (i32.ge_u (local.get $value) (i32.const 256))
              (then
                (local.set $users (i32.sub (i32.load (local.get $value)) (i32.const 1)))
                (if (local.get $users)
                  (then (i32.store (local.get $value) (local.get $users)))
                  (else
                    (i32.store (local.get $value) (local.get $rest))
                    (local.set $rest (local.get $value))))))))
        (local.set $values (i32.shr_u (local.get $values) (i32.const 1)))
        (local.set $slot (i32.add (local.get $slot) (i32.const 8)))
        (br $next)))
    (global.set $dead (local.get $rest))
    (global.set $objects (i32.sub (global.get $objects) (i32.const 1)))
    (local.set $info (i32.and (local.get $info) (i32.const 0xff)))
    (if (i32.eq (local.get $info) (i32.const 255))
      (then
        (if (global.get $fills)
          (then
            (memory.fill
              (i32.add (local.get $object) (i32.const 8))
              (i32.const 0xdd)
              (i32.sub (call $room (local.get $object)) (i32.const 8)))))
        (return_call $give (local.get $object))))
    (if (i32.eq (local.get $info) (i32.const 254))
      (then
        (local.set $value (i32.load offset=16 (local.get $object)))
        (local.set $slot (i32.load offset=20 (local.get $object)))
        (if (local.get $value)
          (then (i32.store offset=20 (local.get $value) (local.get $slot)))
          (else (global.set $cells (local.get $slot))))
        (if (local.get $slot) (then (i32.store offset=16 (local.get $slot) (local.get $value))))
        (global.set $cell_count (i32.sub (global.get $cell_count) (i32.const 1)))
        (local.set $info (i32.const 2))))
    (if (global.get $fills)
      (then
        (local.set $slot (local.get $object))
        (local.set $last (i32.add (local.get $object) (i32.shl (local.get $info) (i32.const 3))))
        (block $filled
          (loop $next
            (br_if $filled (i32.eq (local.get $slot) (local.get $last)))
            (i64.store offset=8 (local.get $slot) (i64.const 0xdddddddddddddddd))
            (local.set $slot (i32.add (local.get $slot) (i32.const 8)))
            (br $next)))))
    (local.set $slot (i32.add (global.get $heads) (i32.shl (local.get $info) (i32.const 2))))
    (i32.store (local.get $object) (i32.load (local.get $slot)))
    (i32.store (local.get $slot) (local.get $object)))

  ;; Gets a new piece, from which objects are cut; the first time also the words for the free ones. The result is 0 if
  ;; there is no memory left.
  (func $grow (result i32)
    (local $piece i32) (local $word i32)
    (if (i32.eqz (global.get $heads))
      (then
        (local.set $piece (call $take (i32.const 1024)))
        (if (i32.eqz (local.get $piece)) (then (return (i32.const 0))))
        (local.set $word (local.get $piece))
        (loop $next
          (i32.store (local.get $word) (i32.const 0))
          (local.set $word (i32.add (local.get $word) (i32.const 4)))
          (br_if $next (i32.lt_u (local.get $word) (i32.add (local.get $piece) (i32.const 1024)))))
        (global.set $heads (local.get $piece))))
    (local.set $piece (call $take (i32.const 65528)))
    (if (i32.eqz (local.get $piece)) (then (return (i32.const 0))))
    (global.set $top (local.get $piece))
    (global.set $end (i32.add (local.get $piece) (i32.const 65528)))
    (i32.const 1))

  ;; A new object with one user. Its slots hold anything, so the caller stores its values before it does anything else.
  ;; $info is the second word, with at most 253 slots. The result is 0 if there is no memory left.
  (func $make (export "make") (param $info i32) (result i32)
    (local $head i32) (local $object i32) (local $size i32)
    (if (global.get $dead)
      (then
        (call $free)
        (if (global.get $dead) (then (call $free)))))
    (local.set $size (i32.and (local.get $info) (i32.const 0xff)))
    (if (i32.eqz (global.get $heads)) (then (if (i32.eqz (call $grow)) (then (return (i32.const 0))))))
    (local.set $head (i32.add (global.get $heads) (i32.shl (local.get $size) (i32.const 2))))
    (local.set $object (i32.load (local.get $head)))
    (if (local.get $object)
      (then (i32.store (local.get $head) (i32.load (local.get $object))))
      (else
        (local.set $size (i32.add (i32.shl (local.get $size) (i32.const 3)) (i32.const 8)))
        (if (i32.gt_u (local.get $size) (i32.sub (global.get $end) (global.get $top)))
          (then (if (i32.eqz (call $grow)) (then (return (i32.const 0))))))
        (local.set $object (global.get $top))
        (global.set $top (i32.add (local.get $object) (local.get $size)))))
    (i32.store (local.get $object) (i32.const 1))
    (i32.store offset=4 (local.get $object) (local.get $info))
    (global.set $objects (i32.add (global.get $objects) (i32.const 1)))
    (local.get $object))

  ;; A new object with one user for $size bytes, which hold anything and no values. The result is 0 if there is not that
  ;; much memory.
  (func (export "make_bytes") (param $size i32) (result i32)
    (local $object i32)
    (if (global.get $dead) (then (call $free)))
    (if (i32.gt_u (local.get $size) (i32.const 0x7ffffff0)) (then (return (i32.const 0))))
    (local.set $object (call $take (i32.add (local.get $size) (i32.const 8))))
    (if (i32.eqz (local.get $object)) (then (return (i32.const 0))))
    (i32.store (local.get $object) (i32.const 1))
    (i32.store offset=4 (local.get $object) (i32.const 255))
    (global.set $objects (i32.add (global.get $objects) (i32.const 1)))
    (local.get $object))

  ;; $value gets another user.
  (func (export "keep") (param $value i32)
    (if (i32.ge_u (local.get $value) (i32.const 256))
      (then (i32.store (local.get $value) (i32.add (i32.load (local.get $value)) (i32.const 1))))))

  ;; $value loses a user.
  (func (export "release") (param $value i32)
    (local $users i32)
    (if (i32.lt_u (local.get $value) (i32.const 256)) (then (return)))
    (local.set $users (i32.sub (i32.load (local.get $value)) (i32.const 1)))
    (if (local.get $users)
      (then (i32.store (local.get $value) (local.get $users)))
      (else
        (i32.store (local.get $value) (global.get $dead))
        (global.set $dead (local.get $value)))))

  ;; Frees at most $most objects that wait. The result is whether others still do.
  (func (export "sweep") (param $most i32) (result i32)
    (block $done
      (loop $next
        (br_if $done (i32.eqz (global.get $dead)))
        (br_if $done (i32.eqz (local.get $most)))
        (call $free)
        (local.set $most (i32.sub (local.get $most) (i32.const 1)))
        (br $next)))
    (i32.ne (global.get $dead) (i32.const 0)))

  ;; Finds the values that only reach themselves, and lets them go.
  ;;
  ;; Each circle leads through a cell of `make_cell`. So this looks at all that those cells reach, and takes the users
  ;; among these objects off the count of each of them. Who has users left has one outside: it stays, and so does all
  ;; that it reaches. The cells of the others are emptied. Then no circle is left, and counting frees them.
  ;;
  ;; Meanwhile, the highest bit of a count says that the object was found, and the next one that it stays. Nothing is
  ;; called between the first change and the last one.
  (func $collect (export "collect")
    (local $block i32) (local $behind i32) (local $at i32) (local $stack i32) (local $top_of_stack i32)
    (local $object i32) (local $values i32) (local $slot i32) (local $value i32) (local $users i32) (local $left i32)
    (local $room i32) (local $full i32)
    ;; Those that wait have no count.
    (block $swept
      (loop $next
        (br_if $swept (i32.eqz (global.get $dead)))
        (call $free)
        (br $next)))
    (global.set $limit (call $twice (global.get $objects)))
    (global.set $cell_limit (call $twice (global.get $cell_count)))
    (if (i32.eqz (global.get $cells)) (then (return)))
    ;; Two lists of objects. How many there will be is not known: $objects leaves out those that stay forever, and those
    ;; that another thread has made.
    (local.set $room (i32.add (select (global.get $objects) (global.get $cell_count)
          (i32.gt_s (global.get $objects) (global.get $cell_count))) (i32.const 64)))
    (loop $again
      ;; Without memory for them, this waits until there are twice as many objects.
      (if (i32.gt_u (local.get $room) (i32.const 0x8000000)) (then (return)))
      (local.set $block (call $take (i32.shl (local.get $room) (i32.const 3))))
      (if (i32.eqz (local.get $block)) (then (return)))
      (local.set $behind (local.get $block))
      (local.set $stack (i32.add (local.get $block) (i32.shl (local.get $room) (i32.const 2))))
      (local.set $top_of_stack (local.get $stack))
      (local.set $full (i32.const 0))
      ;; The cells, and all that they reach.
      (local.set $object (global.get $cells))
      (loop $next
        (i32.store (local.get $object) (i32.or (i32.load (local.get $object)) (i32.const 0x80000000)))
        (i32.store (local.get $behind) (local.get $object))
        (local.set $behind (i32.add (local.get $behind) (i32.const 4)))
        (br_if $next (local.tee $object (i32.load offset=20 (local.get $object)))))
      (local.set $at (local.get $block))
      (block $end
        (loop $next
          (br_if $end (i32.eq (local.get $at) (local.get $behind)))
          (local.set $object (i32.load (local.get $at)))
          (local.set $at (i32.add (local.get $at) (i32.const 4)))
          ;; An object has up to 16 values.
          (if (i32.lt_u (i32.sub (local.get $stack) (local.get $behind)) (i32.const 64))
            (then (local.set $full (i32.const 1)) (br $end)))
          (local.set $values
            (i32.and (i32.shr_u (i32.load offset=4 (local.get $object)) (i32.const 8)) (i32.const 0xffff)))
          (local.set $slot (local.get $object))
          (block $last
            (loop $slots
              (br_if $last (i32.eqz (local.get $values)))
              (if (i32.and (local.get $values) (i32.const 1))
                (then
                  (local.set $value (i32.load offset=8 (local.get $slot)))
                  (if (i32.ge_u (local.get $value) (i32.const 256))
                    (then
                      (local.set $users (i32.sub (i32.load (local.get $value)) (i32.const 1)))
                      (if (i32.ge_s (local.get $users) (i32.const 0))
                        (then
                          (local.set $users (i32.or (local.get $users) (i32.const 0x80000000)))
                          (i32.store (local.get $behind) (local.get $value))
                          (local.set $behind (i32.add (local.get $behind) (i32.const 4)))))
                      (i32.store (local.get $value) (local.get $users))))))
              (local.set $values (i32.shr_u (local.get $values) (i32.const 1)))
              (local.set $slot (i32.add (local.get $slot) (i32.const 8)))
              (br $slots)))
          (br $next)))
      (if (local.get $full)
        (then
          ;; Undoes it for the objects before this one, and starts again with more room.
          (local.set $left (local.get $object))
          (local.set $at (local.get $block))
          (block $end
            (loop $next
              (br_if $end (i32.eq (local.get $at) (local.get $behind)))
              (local.set $object (i32.load (local.get $at)))
              (local.set $at (i32.add (local.get $at) (i32.const 4)))
              (br_if $end (i32.eq (local.get $object) (local.get $left)))
              (local.set $values
                (i32.and (i32.shr_u (i32.load offset=4 (local.get $object)) (i32.const 8)) (i32.const 0xffff)))
              (local.set $slot (local.get $object))
              (block $last
                (loop $slots
                  (br_if $last (i32.eqz (local.get $values)))
                  (if (i32.and (local.get $values) (i32.const 1))
                    (then
                      (local.set $value (i32.load offset=8 (local.get $slot)))
                      (if (i32.ge_u (local.get $value) (i32.const 256))
                        (then
                          (i32.store (local.get $value) (i32.add (i32.load (local.get $value)) (i32.const 1)))))))
                  (local.set $values (i32.shr_u (local.get $values) (i32.const 1)))
                  (local.set $slot (i32.add (local.get $slot) (i32.const 8)))
                  (br $slots)))
              (br $next)))
          (local.set $at (local.get $block))
          (block $end
            (loop $next
              (br_if $end (i32.eq (local.get $at) (local.get $behind)))
              (local.set $object (i32.load (local.get $at)))
              (local.set $at (i32.add (local.get $at) (i32.const 4)))
              (i32.store (local.get $object) (i32.and (i32.load (local.get $object)) (i32.const 0x3fffffff)))
              (br $next)))
          (local.set $room (i32.shl (local.get $room) (i32.const 1)))
          (call $give (local.get $block))
          (br $again))))
    (local.set $left (i32.const 0))
    ;; Those with a user outside, and all that they reach.
    (local.set $at (local.get $block))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $at) (local.get $behind)))
        (local.set $object (i32.load (local.get $at)))
        (local.set $at (i32.add (local.get $at) (i32.const 4)))
        (if (i32.and (i32.load (local.get $object)) (i32.const 0x3fffffff))
          (then
            (i32.store (local.get $object) (i32.or (i32.load (local.get $object)) (i32.const 0x40000000)))
            (i32.store (local.get $top_of_stack) (local.get $object))
            (local.set $top_of_stack (i32.add (local.get $top_of_stack) (i32.const 4)))))
        (br $next)))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $top_of_stack) (local.get $stack)))
        (local.set $top_of_stack (i32.sub (local.get $top_of_stack) (i32.const 4)))
        (local.set $object (i32.load (local.get $top_of_stack)))
        (local.set $values
          (i32.and (i32.shr_u (i32.load offset=4 (local.get $object)) (i32.const 8)) (i32.const 0xffff)))
        (local.set $slot (local.get $object))
        (block $last
          (loop $slots
            (br_if $last (i32.eqz (local.get $values)))
            (if (i32.and (local.get $values) (i32.const 1))
              (then
                (local.set $value (i32.load offset=8 (local.get $slot)))
                (if (i32.ge_u (local.get $value) (i32.const 256))
                  (then
                    (local.set $users (i32.load (local.get $value)))
                    (if (i32.eqz (i32.and (local.get $users) (i32.const 0x40000000)))
                      (then
                        (i32.store (local.get $value) (i32.or (local.get $users) (i32.const 0x40000000)))
                        (i32.store (local.get $top_of_stack) (local.get $value))
                        (local.set $top_of_stack (i32.add (local.get $top_of_stack) (i32.const 4)))))))))
            (local.set $values (i32.shr_u (local.get $values) (i32.const 1)))
            (local.set $slot (i32.add (local.get $slot) (i32.const 8)))
            (br $slots)))
        (br $next)))
    ;; The counts are as before.
    (local.set $at (local.get $block))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $at) (local.get $behind)))
        (local.set $object (i32.load (local.get $at)))
        (local.set $at (i32.add (local.get $at) (i32.const 4)))
        (local.set $values
          (i32.and (i32.shr_u (i32.load offset=4 (local.get $object)) (i32.const 8)) (i32.const 0xffff)))
        (local.set $slot (local.get $object))
        (block $last
          (loop $slots
            (br_if $last (i32.eqz (local.get $values)))
            (if (i32.and (local.get $values) (i32.const 1))
              (then
                (local.set $value (i32.load offset=8 (local.get $slot)))
                (if (i32.ge_u (local.get $value) (i32.const 256))
                  (then
                    (i32.store (local.get $value) (i32.add (i32.load (local.get $value)) (i32.const 1)))))))
            (local.set $values (i32.shr_u (local.get $values) (i32.const 1)))
            (local.set $slot (i32.add (local.get $slot) (i32.const 8)))
            (br $slots)))
        (br $next)))
    ;; The cells that nobody outside reaches.
    (local.set $at (local.get $block))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $at) (local.get $behind)))
        (local.set $object (i32.load (local.get $at)))
        (local.set $at (i32.add (local.get $at) (i32.const 4)))
        (local.set $users (i32.load (local.get $object)))
        (i32.store (local.get $object) (i32.and (local.get $users) (i32.const 0x3fffffff)))
        (if (i32.eqz (i32.and (local.get $users) (i32.const 0x40000000)))
          (then
            (local.set $left (i32.add (local.get $left) (i32.const 1)))
            (if (i32.eq (i32.and (i32.load offset=4 (local.get $object)) (i32.const 0xff)) (i32.const 254))
              (then
                (i32.store (local.get $top_of_stack) (local.get $object))
                (local.set $top_of_stack (i32.add (local.get $top_of_stack) (i32.const 4)))))))
        (br $next)))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $top_of_stack) (local.get $stack)))
        (local.set $top_of_stack (i32.sub (local.get $top_of_stack) (i32.const 4)))
        (local.set $object (i32.load (local.get $top_of_stack)))
        ;; As in `release`. A cell that waits itself keeps its place among those that wait.
        (if (i32.and (i32.load offset=4 (local.get $object)) (i32.const 0x100))
          (then
            (local.set $value (i32.load offset=8 (local.get $object)))
            (i32.store offset=8 (local.get $object) (i32.const 0))
            (if (i32.ge_u (local.get $value) (i32.const 256))
              (then
                (local.set $users (i32.sub (i32.load (local.get $value)) (i32.const 1)))
                (if (local.get $users)
                  (then (i32.store (local.get $value) (local.get $users)))
                  (else
                    (i32.store (local.get $value) (global.get $dead))
                    (global.set $dead (local.get $value))))))))
        (br $next)))
    ;; $left objects are only on their way out.
    (global.set $limit (call $twice (i32.sub (global.get $objects) (local.get $left))))
    (call $give (local.get $block)))

  ;; Twice $count, but $least at least.
  (func $twice (param $count i32) (result i32)
    (if (i32.lt_s (local.get $count) (i32.shr_u (global.get $least) (i32.const 1))) (then (return (global.get $least))))
    (if (i32.gt_s (local.get $count) (i32.const 0x3fffffff)) (then (return (i32.const 0x7fffffff))))
    (i32.shl (local.get $count) (i32.const 1)))

  ;; A new object with one user and one slot, whose value can lead back to it. If it does, `collect` finds that. For
  ;; $info, see `make`: it has one slot. The result is 0 if there is no memory left.
  (func (export "make_cell") (param $info i32) (result i32)
    (local $cell i32) (local $next i32)
    (if (i32.or
          (i32.ge_s (global.get $objects) (global.get $limit))
          (i32.ge_s (global.get $cell_count) (global.get $cell_limit)))
      (then (call $collect)))
    (local.set $info (i32.and (local.get $info) (i32.const 0xffffff00)))
    (local.set $cell (call $make (i32.or (local.get $info) (i32.const 2))))
    (if (i32.eqz (local.get $cell)) (then (return (i32.const 0))))
    (local.set $next (global.get $cells))
    (i32.store offset=4 (local.get $cell) (i32.or (local.get $info) (i32.const 254)))
    (i64.store offset=8 (local.get $cell) (i64.const 0))
    (i32.store offset=16 (local.get $cell) (i32.const 0))
    (i32.store offset=20 (local.get $cell) (local.get $next))
    (if (local.get $next) (then (i32.store offset=16 (local.get $next) (local.get $cell))))
    (global.set $cells (local.get $cell))
    (global.set $cell_count (i32.add (global.get $cell_count) (i32.const 1)))
    (local.get $cell))
)
