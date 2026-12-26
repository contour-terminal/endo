;; SPDX-License-Identifier: Apache-2.0
;;
;; What programs with threads need if their values are counted. All else is as in threads.wat, for which such a value is
;; only a number: a slot, see counted.wat, with the address of a copy that nobody else uses. Whoever gets the number owns
;; the copy.
;;
;; What a function uses from outside is in one object, its luggage: in slot 0 the functions that were made of it, and then a
;; copy of each value. Each thread makes a function of its own, with copies of these copies, so that no count is changed by
;; two threads. The one that began the work ends all of them once no call runs any more.
(module
  ;; include: types.wat
  ;; As in threads.wat.
  (type $pack (func (param $descriptor (ref $descriptor)) (param $values (ref $arguments)) (param $base i32) (result (ref $object))))
  (type $kind (struct
    (field $descriptor (ref $descriptor))
    (field $pack (ref $pack))
    (field $is_builtin i32)))
  (type $kinds (array (ref $kind)))

  (import "memory" "memory" (memory 1 65536 shared))
  (import "heap" "make" (func $make (param i32) (result i32)))
  (import "heap" "release" (func $release (param i32)))
  (import "counted" "copied" (func $copied (param i32 i64) (result i64)))
  (import "threads" "thread_map"
    (func $thread_map (param i32 (ref $kinds) (ref null $cell)) (result (ref null $cell))))
  (import "runtime" "countdown" (global $countdown (mut i32)))
  (import "runtime" "check" (func $check))

  ;; Counts for the next question for Ctrl-C, as in runtime.wat.
  (func $count
    (global.set $countdown (i32.sub (global.get $countdown) (i32.const 1)))
    (if (i32.eqz (global.get $countdown)) (then (call $check))))

  ;; Notes a function that a thread has made of $luggage, which takes over one user. Several threads can do it at once.
  (func (export "note_function") (param $luggage i32) (param $function i32)
    (local $node i32) (local $before i32)
    (local.set $node (call $make (i32.const 2)))
    (if (i32.eqz (local.get $node)) (then (unreachable)))
    (i64.store offset=8 (local.get $node) (i64.extend_i32_u (local.get $function)))
    (loop $again
      (local.set $before (i32.atomic.load offset=8 (local.get $luggage)))
      (i64.store offset=16 (local.get $node) (i64.extend_i32_u (local.get $before)))
      (br_if $again
        (i32.ne
          (i32.atomic.rmw.cmpxchg offset=8 (local.get $luggage) (local.get $before) (local.get $node))
          (local.get $before)))))

  ;; Ends $luggage and all functions that were made of it. No thread uses them any more.
  (func (export "end_luggage") (param $luggage i32)
    (local $node i32) (local $next i32)
    (local.set $node (i32.atomic.load offset=8 (local.get $luggage)))
    (block $end
      (loop $again
        (br_if $end (i32.eqz (local.get $node)))
        (local.set $next (i32.load offset=16 (local.get $node)))
        (call $release (i32.load offset=8 (local.get $node)))
        (call $release (local.get $node))
        (local.set $node (local.get $next))
        (br $again)))
    (call $release (local.get $luggage)))

  ;; `Thread.map` for a work that has no calls yet. $list is lent, and $type describes its elements. $values is 1 if the
  ;; results can have users to count.
  (func (export "map")
    (param $work i32) (param $kinds (ref $kinds)) (param $list i32) (param $type i32) (param $values i32) (result i32)
    (local $first (ref $cell)) (local $last (ref $cell)) (local $new (ref $cell)) (local $rest (ref null $cell))
    (local $result i32) (local $made i32) (local $before i32) (local $info i32)
    ;; Stands in front of the elements.
    (local.set $first (struct.new $cell (ref.null eq) (ref.null $cell)))
    (local.set $last (local.get $first))
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $list)))
        (call $count)
        (local.set $new
          (struct.new $cell
            (struct.new $box_i64 (call $copied (local.get $type) (i64.load offset=8 (local.get $list))))
            (ref.null $cell)))
        (struct.set $cell $tail (local.get $last) (local.get $new))
        (local.set $last (local.get $new))
        (local.set $list (i32.load offset=16 (local.get $list)))
        (br $next)))
    (local.set $rest
      (call $thread_map (local.get $work) (local.get $kinds) (struct.get $cell $tail (local.get $first))))
    ;; A cell has two slots, of which the second always holds a value.
    (local.set $info (i32.or (i32.const 0x202) (i32.shl (local.get $values) (i32.const 8))))
    (block $end
      (loop $next
        (br_if $end (ref.is_null (local.get $rest)))
        (call $count)
        (local.set $made (call $make (local.get $info)))
        (if (i32.eqz (local.get $made)) (then (unreachable)))
        (i64.store offset=8 (local.get $made)
          (struct.get $box_i64 0 (ref.cast (ref $box_i64) (struct.get $cell $head (local.get $rest)))))
        (i64.store offset=16 (local.get $made) (i64.const 0))
        (if (local.get $before)
          (then (i32.store offset=16 (local.get $before) (local.get $made)))
          (else (local.set $result (local.get $made))))
        (local.set $before (local.get $made))
        (local.set $rest (struct.get $cell $tail (local.get $rest)))
        (br $next)))
    (local.get $result))
)
