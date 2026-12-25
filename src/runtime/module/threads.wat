;; SPDX-License-Identifier: Apache-2.0
;;
;; What programs with threads or locks need beside the runtime module: values as bytes for other stores, calls on other
;; threads, and locks. A module of its own, so that no other program has to load it. A session makes an instance of it
;; once a module imports something from `threads`.
(module
  ;; include: types.wat
  ;; How another store makes an object of one kind, see `copied_out`. A module that starts threads has one for each
  ;; kind that can cross, always in the same order.
  ;; Makes an object with this descriptor of the values from $base on, numbers in their boxes.
  (type $pack (func (param $descriptor (ref $descriptor)) (param $values (ref $arguments)) (param $base i32) (result (ref $object))))
  (type $kind (struct
    (field $descriptor (ref $descriptor))
    (field $pack (ref $pack))
    ;; 1 for a type that no file declares: each module has a descriptor of its own for it.
    (field $is_builtin i32)))
  (type $kinds (array (ref $kind)))

  ;; What runs on other threads: ../Threads.hpp. A work is the calls of one function. $place is the number of the
  ;; function among those in its module that go to threads, and $held is what it uses from outside, as `copied_out`
  ;; writes it.
  (import "host" "thread_begin"
    (func $host_thread_begin (param $module i32) (param $place i32) (param $held (ref array)) (result i32)))
  ;; Adds calls that one thread makes one after the other. The arguments are as `copied_out` writes them.
  (import "host" "thread_give" (func $host_thread_give (param $work i32) (param $arguments (ref array))))
  ;; Waits for the results of the next `thread_give`. Results: as `enter`, and what the function returned.
  (import "host" "thread_take" (func $host_thread_take (param $work i32) (result i32 i32 i32 (ref array))))
  ;; Waits until fewer than $limit calls have not ended, and forgets the results of the others. Results: as `enter`.
  (import "host" "thread_wait"
    (func $host_thread_wait (param $work i32) (param $limit i32) (result i32 i32 i32)))
  ;; Ends a work, but also makes the calls that nobody has started, stopped from the beginning: each closes what was
  ;; handed over to it.
  (import "host" "thread_finish" (func $host_thread_finish (param $work i32)))
  ;; Ends a work, also one that is not complete: when it returns, no call of it runs any more.
  (import "host" "thread_end" (func $host_thread_end (param $work i32)))

  ;; The locks of a program: ../Locks.hpp. What one guards is as `copied_out` writes it. Results: a LockRefusal, or 0;
  ;; and what the lock guards.
  (import "host" "lock_make" (func $host_lock_make (param $content (ref array)) (param $level i64) (result i64)))
  (import "host" "lock_take" (func $host_lock_take (param $lock i64) (result i32 (ref array))))
  ;; Gives the lock back that was taken last: as it was, with another content, or broken.
  (import "host" "lock_leave" (func $host_lock_leave (param $lock i64)))
  (import "host" "lock_change" (func $host_lock_change (param $lock i64) (param $content (ref array))))
  (import "host" "lock_break" (func $host_lock_break (param $lock i64)))

  (import "runtime" "failure" (tag $failure (param i32 i32)))
  (import "runtime" "exit" (tag $exit (param i32)))
  (import "runtime" "cancelled" (tag $cancelled))
  (import "runtime" "countdown" (global $countdown (mut i32)))
  (import "runtime" "unit" (global $the_unit (ref $unit)))
  (import "runtime" "descriptors" (global $descriptors (ref $descriptors)))
  (import "runtime" "check" (func $check))
  (import "runtime" "begin_cleanup" (func $begin_cleanup))
  (import "runtime" "end_cleanup" (func $end_cleanup))
  (import "runtime" "cleaned" (func $cleaned))
  (import "runtime" "apply_many" (func $apply_many (type $code_many)))
  (import "runtime" "fields_of" (func $fields_of (param (ref $object)) (result (ref $values))))
  (import "runtime" "slice" (func $slice (param (ref $arguments) i32 i32) (result (ref $arguments))))
  (import "runtime" "read_number" (func $read_number (param (ref $string) i32 i32) (result i64)))
  (import "runtime" "equal_values" (func $equal_values (param eqref eqref) (result i32)))
  (import "runtime" "enter" (func $enter (param (ref $program)) (result i32 i32 i32)))

  ;; Counts for the next question for Ctrl-C, as in runtime.wat.
  (func $count
    (global.set $countdown (i32.sub (global.get $countdown) (i32.const 1)))
    (if (i32.eqz (global.get $countdown)) (then (call $check))))

  ;; ---- Copies for other threads
  ;;
  ;; A store belongs to one thread, so what goes to another one becomes bytes. A value is written before its parts,
  ;; and each piece ends with a byte that says what it is. Read from the end, the parts come first, so that reading
  ;; needs only a stack of values, and neither direction calls itself, however deep a value is:
  ;;
  ;;    0  ()       3 i8, 4 i16, 5 i32, 6 u8, 7 u16, 8 u32, 11 f32: 4 bytes in front
  ;;    1  true     9 i64, 10 u64, 12 f64: 8 bytes in front
  ;;    2  false   13 a text: its bytes, and 4 bytes for its length
  ;;   14  a bigint: its digits, 4 bytes for their number, 1 if it is negative
  ;;   15  a list: 4 bytes for its length; its last element is read last
  ;;   16  an object: 2 bytes for its place in the $kinds
  ;;   17  a buffer of numbers: 4 bytes each for its $count, $kind and $address. The numbers stay where they are, so
  ;;       only one side may close it: the taker of one that is handed over, the owner of one that is lent.

  (type $bytes (struct (field $text (mut (ref $string))) (field $used (mut i32))))

  ;; Makes room for $size more bytes.
  (func $reserve (param $bytes (ref $bytes)) (param $size i32)
    (local $old (ref $string)) (local $new (ref $string)) (local $needed i32)
    (local.set $old (struct.get $bytes $text (local.get $bytes)))
    (local.set $needed (i32.add (struct.get $bytes $used (local.get $bytes)) (local.get $size)))
    ;; More than an array can have.
    (if (i32.lt_s (local.get $needed) (i32.const 0)) (then (unreachable)))
    (if (i32.le_u (local.get $needed) (array.len (local.get $old))) (then (return)))
    (local.set $new
      (array.new_default $string
        (select (local.get $needed) (i32.mul (array.len (local.get $old)) (i32.const 2))
          (i32.or
            (i32.gt_u (local.get $needed) (i32.mul (array.len (local.get $old)) (i32.const 2)))
            (i32.ge_u (array.len (local.get $old)) (i32.const 0x3fffffff))))))
    (array.copy $string $string
      (local.get $new) (i32.const 0)
      (local.get $old) (i32.const 0) (struct.get $bytes $used (local.get $bytes)))
    (struct.set $bytes $text (local.get $bytes) (local.get $new)))

  ;; Adds the lowest $size bytes of a number, the lowest one first.
  (func $put (param $bytes (ref $bytes)) (param $value i64) (param $size i32)
    (local $text (ref $string)) (local $at i32)
    (call $reserve (local.get $bytes) (local.get $size))
    (local.set $text (struct.get $bytes $text (local.get $bytes)))
    (local.set $at (struct.get $bytes $used (local.get $bytes)))
    (loop $next
      (array.set $string (local.get $text) (local.get $at) (i32.wrap_i64 (local.get $value)))
      (local.set $value (i64.shr_u (local.get $value) (i64.const 8)))
      (local.set $at (i32.add (local.get $at) (i32.const 1)))
      (local.set $size (i32.sub (local.get $size) (i32.const 1)))
      (br_if $next (local.get $size)))
    (struct.set $bytes $used (local.get $bytes) (local.get $at)))

  ;; Adds a number and what it is.
  (func $put_as (param $bytes (ref $bytes)) (param $value i64) (param $size i32) (param $what i32)
    (call $put (local.get $bytes) (local.get $value) (local.get $size))
    (call $put (local.get $bytes) (i64.extend_i32_u (local.get $what)) (i32.const 1)))

  (func $put_text (param $bytes (ref $bytes)) (param $text (ref $string))
    (call $reserve (local.get $bytes) (array.len (local.get $text)))
    (array.copy $string $string
      (struct.get $bytes $text (local.get $bytes)) (struct.get $bytes $used (local.get $bytes))
      (local.get $text) (i32.const 0) (array.len (local.get $text)))
    (struct.set $bytes $used (local.get $bytes)
      (i32.add (struct.get $bytes $used (local.get $bytes)) (array.len (local.get $text))))
    (call $put_as (local.get $bytes)
      (i64.extend_i32_u (array.len (local.get $text))) (i32.const 4) (i32.const 13)))

  (func $put_bigint (param $bytes (ref $bytes)) (param $value (ref $bigint))
    (local $digits (ref $magnitude)) (local $index i32)
    (local.set $digits (struct.get $bigint $digits (local.get $value)))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (array.len (local.get $digits))))
        (call $count)
        (call $put (local.get $bytes)
          (i64.extend_i32_u (array.get $magnitude (local.get $digits) (local.get $index))) (i32.const 4))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    (call $put (local.get $bytes) (i64.extend_i32_u (array.len (local.get $digits))) (i32.const 4))
    (call $put_as (local.get $bytes)
      (i64.extend_i32_u (struct.get $bigint $negative (local.get $value))) (i32.const 1) (i32.const 14)))

  ;; The place of a descriptor in $kinds. One that is not there is a mistake of the code generator, and traps.
  (func $kind_of (param $descriptor (ref $descriptor)) (param $kinds (ref $kinds)) (result i32)
    (local $index i32) (local $kind (ref $kind))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (array.len (local.get $kinds))))
        (if (ref.eq
              (local.get $descriptor)
              (struct.get $kind $descriptor (array.get $kinds (local.get $kinds) (local.get $index))))
          (then (return (local.get $index))))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    ;; It is that of a built-in type, made by another module.
    (local.set $index (i32.const 0))
    (loop $next
      (local.set $kind (array.get $kinds (local.get $kinds) (local.get $index)))
      (if (struct.get $kind $is_builtin (local.get $kind))
        (then
          (if (call $same_kind (local.get $descriptor) (struct.get $kind $descriptor (local.get $kind)))
            (then (return (local.get $index))))))
      (local.set $index (i32.add (local.get $index) (i32.const 1)))
      (br $next))
    (unreachable))

  ;; Whether two descriptors say the same of a built-in type.
  (func $same_kind (param $left (ref $descriptor)) (param $right (ref $descriptor)) (result i32)
    (if (i32.ne (struct.get $descriptor $kind (local.get $left)) (struct.get $descriptor $kind (local.get $right)))
      (then (return (i32.const 0))))
    (if (i32.ne
          (struct.get $descriptor $case_number (local.get $left))
          (struct.get $descriptor $case_number (local.get $right)))
      (then (return (i32.const 0))))
    (if (i32.ne
          (array.len (struct.get $descriptor $field_names (local.get $left)))
          (array.len (struct.get $descriptor $field_names (local.get $right))))
      (then (return (i32.const 0))))
    (call $equal_values
      (struct.get $descriptor $type_name (local.get $left))
      (struct.get $descriptor $type_name (local.get $right))))

  ;; $values with room for one more.
  (func $with_room (param $values (ref $arguments)) (param $used i32) (result (ref $arguments))
    (local $new (ref $arguments))
    (if (i32.lt_u (local.get $used) (array.len (local.get $values))) (then (return (local.get $values))))
    (local.set $new (array.new_default $arguments (i32.mul (array.len (local.get $values)) (i32.const 2))))
    (array.copy $arguments $arguments
      (local.get $new) (i32.const 0) (local.get $values) (i32.const 0) (local.get $used))
    (local.get $new))

  (func $put_buffer (param $bytes (ref $bytes)) (param $buffer (ref $growing))
    ;; References cannot cross. The checker does not let them come here, and an empty buffer has no kind yet.
    (if (i32.and
          (i32.eqz (struct.get $growing $kind (local.get $buffer)))
          (i32.ne (struct.get $growing $count (local.get $buffer)) (i32.const 0)))
      (then (unreachable)))
    (call $put (local.get $bytes) (i64.extend_i32_u (struct.get $growing $count (local.get $buffer))) (i32.const 4))
    (call $put (local.get $bytes) (i64.extend_i32_u (struct.get $growing $kind (local.get $buffer))) (i32.const 4))
    (call $put_as (local.get $bytes)
      (i64.extend_i32_u (struct.get $growing $address (local.get $buffer))) (i32.const 4) (i32.const 17)))

  ;; Writes values for another store. A function, `ref`, `lazy` or `seq` in them is a mistake of the checker, and
  ;; traps.
  (func $copied_out (export "copied_out") (param $values (ref $arguments)) (param $kinds (ref $kinds))
    (result (ref $string))
    (local $bytes (ref $bytes)) (local $todo (ref $arguments)) (local $top i32) (local $value eqref)
    (local $cell (ref null $cell)) (local $length i32) (local $object (ref $object)) (local $parts (ref $values))
    (local $index i32) (local $result (ref $string))
    (local.set $bytes (struct.new $bytes (array.new_default $string (i32.const 64)) (i32.const 0)))
    (local.set $top (array.len (local.get $values)))
    (local.set $todo (array.new_default $arguments (i32.add (local.get $top) (i32.const 16))))
    (array.copy $arguments $arguments
      (local.get $todo) (i32.const 0) (local.get $values) (i32.const 0) (local.get $top))
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $top)))
        (call $count)
        (local.set $top (i32.sub (local.get $top) (i32.const 1)))
        (local.set $value (array.get $arguments (local.get $todo) (local.get $top)))
        ;; A list
        (if (ref.test (ref null $cell) (local.get $value))
          (then
            (local.set $cell (ref.cast (ref null $cell) (local.get $value)))
            (local.set $length (i32.const 0))
            (block $last
              (loop $element
                (br_if $last (ref.is_null (local.get $cell)))
                (call $count)
                (local.set $todo (call $with_room (local.get $todo) (local.get $top)))
                (array.set $arguments (local.get $todo) (local.get $top) (struct.get $cell $head (local.get $cell)))
                (local.set $top (i32.add (local.get $top) (i32.const 1)))
                (local.set $length (i32.add (local.get $length) (i32.const 1)))
                (local.set $cell (struct.get $cell $tail (local.get $cell)))
                (br $element)))
            (call $put_as (local.get $bytes) (i64.extend_i32_u (local.get $length)) (i32.const 4) (i32.const 15))
            (br $next)))
        (if (ref.test (ref $object) (local.get $value))
          (then
            (local.set $object (ref.cast (ref $object) (local.get $value)))
            (local.set $parts (call $fields_of (local.get $object)))
            (local.set $index (i32.const 0))
            (block $last
              (loop $part
                (br_if $last (i32.eq (local.get $index) (array.len (local.get $parts))))
                (local.set $todo (call $with_room (local.get $todo) (local.get $top)))
                (array.set $arguments (local.get $todo) (local.get $top)
                  (array.get $values (local.get $parts) (local.get $index)))
                (local.set $top (i32.add (local.get $top) (i32.const 1)))
                (local.set $index (i32.add (local.get $index) (i32.const 1)))
                (br $part)))
            (call $put_as (local.get $bytes)
              (i64.extend_i32_u
                (call $kind_of (struct.get $object $descriptor (local.get $object)) (local.get $kinds)))
              (i32.const 2) (i32.const 16))
            (br $next)))
        (if (ref.test (ref $growing) (local.get $value))
          (then
            (call $put_buffer (local.get $bytes) (ref.cast (ref $growing) (local.get $value)))
            (br $next)))
        (call $put_plain (local.get $bytes) (local.get $value))
        (br $next)))
    (local.set $result (array.new_default $string (struct.get $bytes $used (local.get $bytes))))
    (array.copy $string $string
      (local.get $result) (i32.const 0)
      (struct.get $bytes $text (local.get $bytes)) (i32.const 0) (array.len (local.get $result)))
    (local.get $result))

  ;; Writes a value without parts.
  (func $put_plain (param $bytes (ref $bytes)) (param $value eqref)
    (block $f64 (result (ref $box_f64)) (block $f32 (result (ref $box_f32))
    (block $u32 (result (ref $box_u32)) (block $u16 (result (ref $box_u16)) (block $u8 (result (ref $box_u8))
    (block $i32 (result (ref $box_i32)) (block $i16 (result (ref $box_i16)) (block $i8 (result (ref $box_i8))
    (block $bigint (result (ref $bigint)) (block $u64 (result (ref $box_u64)) (block $i64 (result (ref $box_i64))
    (block $bool (result (ref $box_bool)) (block $string (result (ref $string))
      (local.get $value)
      (br_on_cast $string eqref (ref $string))
      (br_on_cast $bool eqref (ref $box_bool))
      (br_on_cast $i64 eqref (ref $box_i64))
      (br_on_cast $u64 eqref (ref $box_u64))
      (br_on_cast $bigint eqref (ref $bigint))
      (br_on_cast $i8 eqref (ref $box_i8))
      (br_on_cast $i16 eqref (ref $box_i16))
      (br_on_cast $i32 eqref (ref $box_i32))
      (br_on_cast $u8 eqref (ref $box_u8))
      (br_on_cast $u16 eqref (ref $box_u16))
      (br_on_cast $u32 eqref (ref $box_u32))
      (br_on_cast $f32 eqref (ref $box_f32))
      (br_on_cast $f64 eqref (ref $box_f64))
      (drop (ref.cast (ref $unit)))
      (call $put (local.get $bytes) (i64.const 0) (i32.const 1))
      (return))
      (local.set $value)
      (call $put_text (local.get $bytes) (ref.cast (ref $string) (local.get $value)))
      (return))
      (struct.get $box_bool 0)
      (if (then (call $put (local.get $bytes) (i64.const 1) (i32.const 1)))
        (else (call $put (local.get $bytes) (i64.const 2) (i32.const 1))))
      (return))
      (local.set $value)
      (call $put_as (local.get $bytes)
        (struct.get $box_i64 0 (ref.cast (ref $box_i64) (local.get $value))) (i32.const 8) (i32.const 9))
      (return))
      (local.set $value)
      (call $put_as (local.get $bytes)
        (struct.get $box_u64 0 (ref.cast (ref $box_u64) (local.get $value))) (i32.const 8) (i32.const 10))
      (return))
      (local.set $value)
      (call $put_bigint (local.get $bytes) (ref.cast (ref $bigint) (local.get $value)))
      (return))
      (drop) (call $put_small (local.get $bytes) (local.get $value) (i32.const 3)) (return))
      (drop) (call $put_small (local.get $bytes) (local.get $value) (i32.const 4)) (return))
      (drop) (call $put_small (local.get $bytes) (local.get $value) (i32.const 5)) (return))
      (drop) (call $put_small (local.get $bytes) (local.get $value) (i32.const 6)) (return))
      (drop) (call $put_small (local.get $bytes) (local.get $value) (i32.const 7)) (return))
      (drop) (call $put_small (local.get $bytes) (local.get $value) (i32.const 8)) (return))
      (local.set $value)
      (call $put_as (local.get $bytes)
        (i64.extend_i32_u
          (i32.reinterpret_f32 (struct.get $box_f32 0 (ref.cast (ref $box_f32) (local.get $value)))))
        (i32.const 4) (i32.const 11))
      (return))
    (local.set $value)
    (call $put_as (local.get $bytes)
      (i64.reinterpret_f64 (struct.get $box_f64 0 (ref.cast (ref $box_f64) (local.get $value))))
      (i32.const 8) (i32.const 12)))

  ;; Writes an integer of at most 32 bits.
  (func $put_small (param $bytes (ref $bytes)) (param $value eqref) (param $what i32)
    (call $put_as (local.get $bytes)
      (i64.extend_i32_u
        (if (result i32) (i32.lt_u (local.get $what) (i32.const 6))
          (then (struct.get $box_signed 0 (ref.cast (ref $box_signed) (local.get $value))))
          (else (struct.get $box_unsigned 0 (ref.cast (ref $box_unsigned) (local.get $value))))))
      (i32.const 4) (local.get $what)))

  ;; The values that `copied_out` has written, also in another store.
  (func $copied_in (export "copied_in") (param $code (ref array)) (param $kinds (ref $kinds)) (result (ref $arguments))
    (local $text (ref $string)) (local $at i32) (local $what i32) (local $stack (ref $arguments)) (local $top i32)
    (local $value eqref) (local $length i32) (local $cell (ref null $cell)) (local $kind (ref $kind))
    (local $digits (ref $magnitude)) (local $result (ref $arguments)) (local $negative i32)
    (local.set $text (ref.cast (ref $string) (local.get $code)))
    (local.set $at (array.len (local.get $text)))
    (local.set $stack (array.new_default $arguments (i32.const 16)))
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $at)))
        (call $count)
        (local.set $at (i32.sub (local.get $at) (i32.const 1)))
        (local.set $what (array.get_u $string (local.get $text) (local.get $at)))
        (block $push
          (block $buffer (block $object (block $list (block $bigint (block $string (block $wide (block $narrow (block $bool (block $unit
            (br_table $unit $bool $bool $narrow $narrow $narrow $narrow $narrow $narrow $wide $wide $narrow $wide
              $string $bigint $list $object $buffer (local.get $what)))
            (local.set $value (global.get $the_unit))
            (br $push))
            (local.set $value (struct.new $box_bool (i32.eq (local.get $what) (i32.const 1))))
            (br $push))
            (local.set $at (i32.sub (local.get $at) (i32.const 4)))
            (local.set $value
              (call $narrow
                (i32.wrap_i64 (call $read_number (local.get $text) (local.get $at) (i32.const 4)))
                (local.get $what)))
            (br $push))
            (local.set $at (i32.sub (local.get $at) (i32.const 8)))
            (local.set $value
              (call $wide
                (call $read_number (local.get $text) (local.get $at) (i32.const 8)) (local.get $what)))
            (br $push))
            (local.set $at (i32.sub (local.get $at) (i32.const 4)))
            (local.set $length
              (i32.wrap_i64 (call $read_number (local.get $text) (local.get $at) (i32.const 4))))
            (local.set $at (i32.sub (local.get $at) (local.get $length)))
            (local.set $value (call $part_of (local.get $text) (local.get $at) (local.get $length)))
            (br $push))
            (local.set $at (i32.sub (local.get $at) (i32.const 1)))
            (local.set $negative (array.get_u $string (local.get $text) (local.get $at)))
            (local.set $at (i32.sub (local.get $at) (i32.const 4)))
            (local.set $length
              (i32.wrap_i64 (call $read_number (local.get $text) (local.get $at) (i32.const 4))))
            (local.set $digits (array.new_default $magnitude (local.get $length)))
            (block $last
              (loop $digit
                (br_if $last (i32.eqz (local.get $length)))
                (call $count)
                (local.set $length (i32.sub (local.get $length) (i32.const 1)))
                (local.set $at (i32.sub (local.get $at) (i32.const 4)))
                (array.set $magnitude (local.get $digits) (local.get $length)
                  (i32.wrap_i64 (call $read_number (local.get $text) (local.get $at) (i32.const 4))))
                (br $digit)))
            (local.set $value (struct.new $bigint (local.get $negative) (local.get $digits)))
            (br $push))
            (local.set $at (i32.sub (local.get $at) (i32.const 4)))
            (local.set $length
              (i32.wrap_i64 (call $read_number (local.get $text) (local.get $at) (i32.const 4))))
            (local.set $cell (ref.null $cell))
            (block $last
              (loop $element
                (br_if $last (i32.eqz (local.get $length)))
                (call $count)
                (local.set $length (i32.sub (local.get $length) (i32.const 1)))
                (local.set $top (i32.sub (local.get $top) (i32.const 1)))
                (local.set $cell
                  (struct.new $cell (array.get $arguments (local.get $stack) (local.get $top)) (local.get $cell)))
                (br $element)))
            (local.set $value (local.get $cell))
            (br $push))
          (local.set $at (i32.sub (local.get $at) (i32.const 2)))
          (local.set $kind
            (array.get $kinds (local.get $kinds)
              (i32.wrap_i64 (call $read_number (local.get $text) (local.get $at) (i32.const 2)))))
          (local.set $top
            (i32.sub (local.get $top)
              (array.len
                (struct.get $descriptor $field_names (struct.get $kind $descriptor (local.get $kind))))))
          (local.set $value
            (call_ref $pack
              (struct.get $kind $descriptor (local.get $kind))
              (local.get $stack)
              (local.get $top)
              (struct.get $kind $pack (local.get $kind))))
          (br $push))
          (local.set $at (i32.sub (local.get $at) (i32.const 12)))
          (local.set $value
            (struct.new $growing
              (array.new_fixed $slots 0)
              (i32.wrap_i64 (call $read_number (local.get $text) (local.get $at) (i32.const 4)))
              (i32.wrap_i64 (call $read_number (local.get $text) (i32.add (local.get $at) (i32.const 4)) (i32.const 4)))
              (i32.wrap_i64 (call $read_number (local.get $text) (i32.add (local.get $at) (i32.const 8)) (i32.const 4))))))
        (local.set $stack (call $with_room (local.get $stack) (local.get $top)))
        (array.set $arguments (local.get $stack) (local.get $top) (local.get $value))
        (local.set $top (i32.add (local.get $top) (i32.const 1)))
        (br $next)))
    (local.set $result (array.new_default $arguments (local.get $top)))
    (array.copy $arguments $arguments
      (local.get $result) (i32.const 0) (local.get $stack) (i32.const 0) (local.get $top))
    (local.get $result))

  ;; A number of 32 bits in the box that $what names.
  (func $narrow (param $bits i32) (param $what i32) (result eqref)
    (block $f32 (block $u32 (block $u16 (block $u8 (block $i32 (block $i16 (block $i8
      (br_table $i8 $i16 $i32 $u8 $u16 $u32 $f32 (i32.sub (local.get $what) (i32.const 3))))
      (return (struct.new $box_i8 (local.get $bits))))
      (return (struct.new $box_i16 (local.get $bits))))
      (return (struct.new $box_i32 (local.get $bits))))
      (return (struct.new $box_u8 (local.get $bits))))
      (return (struct.new $box_u16 (local.get $bits))))
      (return (struct.new $box_u32 (local.get $bits))))
    (struct.new $box_f32 (f32.reinterpret_i32 (local.get $bits))))

  ;; The same for 64 bits.
  (func $wide (param $bits i64) (param $what i32) (result eqref)
    (if (i32.eq (local.get $what) (i32.const 9)) (then (return (struct.new $box_i64 (local.get $bits)))))
    (if (i32.eq (local.get $what) (i32.const 10)) (then (return (struct.new $box_u64 (local.get $bits)))))
    (struct.new $box_f64 (f64.reinterpret_i64 (local.get $bits))))

  ;; $length bytes of a text from $start on, as a text of its own.
  (func $part_of (param $text (ref $string)) (param $start i32) (param $length i32) (result (ref $string))
    (local $part (ref $string))
    (local.set $part (array.new_default $string (local.get $length)))
    (array.copy $string $string
      (local.get $part) (i32.const 0) (local.get $text) (local.get $start) (local.get $length))
    (local.get $part))

  ;; ---- Threads

  ;; Begins a work, see `thread_begin`.
  (func (export "thread_start")
    (param $module i32) (param $place i32) (param $held (ref $arguments)) (param $kinds (ref $kinds)) (result i32)
    (call $host_thread_begin (local.get $module) (local.get $place)
      (call $copied_out (local.get $held) (local.get $kinds))))

  ;; Adds a call for each of $values, which one thread makes one after the other.
  (func $give (param $work i32) (param $values (ref $arguments)) (param $kinds (ref $kinds))
    (call $host_thread_give (local.get $work) (call $copied_out (local.get $values) (local.get $kinds))))

  ;; The results of the next `give`. If a call ended in another way, this one ends so, too.
  (func $take (param $work i32) (param $kinds (ref $kinds)) (result (ref $arguments))
    (local $ending i32) (local $first i32) (local $second i32) (local $code (ref array))
    (call $host_thread_take (local.get $work))
    (local.set $code) (local.set $second) (local.set $first) (local.set $ending)
    (call $end_as (local.get $ending) (local.get $first) (local.get $second))
    (call $copied_in (local.get $code) (local.get $kinds)))

  ;; Ends in the same way as a call on another thread, see `enter`. Does nothing if that has returned.
  (func $end_as (param $ending i32) (param $first i32) (param $second i32)
    (if (i32.eqz (local.get $ending)) (then (return)))
    (if (i32.eq (local.get $ending) (i32.const 1))
      (then (throw $failure (local.get $first) (local.get $second))))
    (if (i32.eq (local.get $ending) (i32.const 2)) (then (throw $exit (local.get $first))))
    (throw $cancelled))

  ;; Waits until fewer than $limit calls have not ended.
  (func $wait_for_fewer (param $work i32) (param $limit i32)
    (call $end_as (call $host_thread_wait (local.get $work) (local.get $limit))))

  ;; How many elements of a list go to a thread at once. A list of up to 512 elements goes one by one, since each can
  ;; take long. A longer one makes 512 calls at most, so that many small calls cost little.
  (func $chunk_for (param $list (ref null $cell)) (result i32) (local $length i32)
    (block $end
      (loop $next
        (br_if $end (ref.is_null (local.get $list)))
        (call $count)
        (local.set $length (i32.add (local.get $length) (i32.const 1)))
        (local.set $list (struct.get $cell $tail (local.get $list)))
        (br $next)))
    (i32.shr_u (i32.add (local.get $length) (i32.const 511)) (i32.const 9)))

  ;; `Thread.map` for a work that has no calls yet.
  (func (export "thread_map") (param $work i32) (param $kinds (ref $kinds)) (param $list (ref null $cell))
    (result (ref null $cell))
    (local $rest (ref null $cell)) (local $first (ref $cell)) (local $last (ref $cell)) (local $new (ref $cell))
    (local $chunk i32) (local $calls i32) (local $index i32) (local $values (ref $arguments))
    ;; Stands in front of the results.
    (local.set $first (struct.new $cell (ref.null eq) (ref.null $cell)))
    (local.set $last (local.get $first))
    (block $threw (result exnref)
      (try_table (catch_all_ref $threw)
        (local.set $chunk (call $chunk_for (local.get $list)))
        (local.set $rest (local.get $list))
        (block $end
          (loop $next
            (br_if $end (ref.is_null (local.get $rest)))
            (local.set $values (array.new_default $arguments (local.get $chunk)))
            (local.set $index (i32.const 0))
            (block $full
              (loop $element
                (br_if $full (ref.is_null (local.get $rest)))
                (br_if $full (i32.eq (local.get $index) (local.get $chunk)))
                (call $count)
                (array.set $arguments (local.get $values) (local.get $index)
                  (struct.get $cell $head (local.get $rest)))
                (local.set $rest (struct.get $cell $tail (local.get $rest)))
                (local.set $index (i32.add (local.get $index) (i32.const 1)))
                (br $element)))
            (call $give (local.get $work)
              (call $slice (local.get $values) (i32.const 0) (local.get $index)) (local.get $kinds))
            (local.set $calls (i32.add (local.get $calls) (i32.const 1)))
            (br $next)))
        (block $end
          (loop $next
            (br_if $end (i32.eqz (local.get $calls)))
            (local.set $calls (i32.sub (local.get $calls) (i32.const 1)))
            (local.set $values (call $take (local.get $work) (local.get $kinds)))
            (local.set $index (i32.const 0))
            (block $done
              (loop $element
                (br_if $done (i32.eq (local.get $index) (array.len (local.get $values))))
                (call $count)
                (local.set $new
                  (struct.new $cell
                    (array.get $arguments (local.get $values) (local.get $index)) (ref.null $cell)))
                (struct.set $cell $tail (local.get $last) (local.get $new))
                (local.set $last (local.get $new))
                (local.set $index (i32.add (local.get $index) (i32.const 1)))
                (br $element)))
            (br $next))))
      (call $host_thread_end (local.get $work))
      (return (struct.get $cell $tail (local.get $first))))
    (call $host_thread_end (local.get $work))
    (throw_ref))

  ;; `Thread.serve` for a work that has no calls yet. At most $count of them run at once.
  (func (export "thread_serve")
    (param $work i32) (param $kinds (ref $kinds)) (param $count i64) (param $next (ref $function))
    (local $limit i32) (local $value eqref)
    (local.set $limit
      (i32.wrap_i64
        (select (i64.const 1)
          (select (i64.const 1024) (local.get $count) (i64.gt_s (local.get $count) (i64.const 1024)))
          (i64.lt_s (local.get $count) (i64.const 1)))))
    (block $threw (result exnref)
      (try_table (catch_all_ref $threw)
        (block $end
          (loop $again
            (call $count)
            ;; First, so that no value waits here for its turn.
            (call $wait_for_fewer (local.get $work) (local.get $limit))
            (local.set $value
              (call $apply_many (local.get $next) (array.new_fixed $arguments 1 (global.get $the_unit))))
            ;; `None`
            (br_if $end (i32.eqz (ref.test (ref $object_value) (local.get $value))))
            ;; Nobody owns the value until it is given, so Ctrl-C has to wait, as in a cleanup.
            (call $begin_cleanup)
            (call $give (local.get $work)
              (array.new_fixed $arguments 1 (struct.get $object_value 1 (ref.cast (ref $object_value) (local.get $value))))
              (local.get $kinds))
            (call $end_cleanup)
            (call $cleaned)
            (br $again)))
        (call $wait_for_fewer (local.get $work) (i32.const 1)))
      (call $host_thread_finish (local.get $work))
      (return))
    (call $host_thread_finish (local.get $work))
    (throw_ref))

  ;; `Thread.both` for two works that have no calls yet.
  (func (export "thread_both")
    (param $left i32) (param $left_kinds (ref $kinds)) (param $right i32) (param $right_kinds (ref $kinds))
    (result eqref eqref)
    (local $first eqref) (local $second eqref) (local $nothing (ref $arguments))
    (block $threw (result exnref)
      (try_table (catch_all_ref $threw)
        (local.set $nothing (array.new_fixed $arguments 1 (global.get $the_unit)))
        (call $give (local.get $left) (local.get $nothing) (local.get $left_kinds))
        (call $give (local.get $right) (local.get $nothing) (local.get $right_kinds))
        (local.set $first
          (array.get $arguments (call $take (local.get $left) (local.get $left_kinds)) (i32.const 0)))
        (local.set $second
          (array.get $arguments (call $take (local.get $right) (local.get $right_kinds)) (i32.const 0))))
      (call $host_thread_end (local.get $left))
      (call $host_thread_end (local.get $right))
      (return (local.get $first) (local.get $second)))
    (call $host_thread_end (local.get $left))
    (call $host_thread_end (local.get $right))
    (throw_ref))

  ;; Calls $callee with each argument that $code holds, and writes the results, all of it for other stores.
  (func $call_copied (export "call_copied")
    (param $callee (ref struct)) (param $code (ref array)) (param $kinds (ref array)) (result (ref array))
    (local $known (ref $kinds)) (local $function (ref $function)) (local $values (ref $arguments)) (local $index i32)
    (local.set $known (ref.cast (ref $kinds) (local.get $kinds)))
    (local.set $function (ref.cast (ref $function) (local.get $callee)))
    ;; If values were handed over, nobody owns them before the call, so Ctrl-C has to wait.
    (call $begin_cleanup)
    (local.set $values (call $copied_in (local.get $code) (local.get $known)))
    ;; The function counts before it has its argument. If it could ask for Ctrl-C there, the value would be lost. So
    ;; this asks now, where a stop is only noted, and the next question comes much later.
    (if (i32.lt_u (global.get $countdown) (i32.const 64)) (then (call $check)))
    (call $end_cleanup)
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (array.len (local.get $values))))
        (array.set $arguments (local.get $values) (local.get $index)
          (call $apply_many (local.get $function)
            (array.new_fixed $arguments 1 (array.get $arguments (local.get $values) (local.get $index)))))
        (call $count)
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    (call $copied_out (local.get $values) (local.get $known)))

  ;; ---- Locks

  ;; A lock with a level and what it guards.
  (func (export "lock_make") (param $level i64) (param $value eqref) (param $kinds (ref $kinds))
    (result (ref $object_number))
    ;; A level out of range is a RuntimeCheck.
    (if (i64.gt_u (local.get $level) (i64.const 4294967294))
      (then (throw $failure (i32.const -1) (i32.const 4))))
    (struct.new $object_number
      ;; ObjectFormId::Lock
      (ref.as_non_null (array.get $descriptors (global.get $descriptors) (i32.const 14)))
      (call $host_lock_make
        (call $copied_out (array.new_fixed $arguments 1 (local.get $value)) (local.get $kinds))
        (local.get $level))))

  ;; Takes a lock. What it guards.
  (func $lock_take (param $lock i64) (param $kinds (ref $kinds)) (result eqref)
    (local $refusal i32) (local $code (ref array))
    (call $host_lock_take (local.get $lock))
    (local.set $code) (local.set $refusal)
    ;; LockRefusal and RuntimeCheck: broken, wrong order.
    (if (local.get $refusal)
      (then (throw $failure (i32.const -1) (i32.add (local.get $refusal) (i32.const 1)))))
    (array.get $arguments (call $copied_in (local.get $code) (local.get $kinds)) (i32.const 0)))

  ;; `Lock.read`. The lock is held until the function has returned, as for a change.
  (func (export "lock_read")
    (param $lock (ref $object_number)) (param $function (ref $function)) (param $kinds (ref $kinds)) (result eqref)
    (local $number i64) (local $result eqref)
    (local.set $number (struct.get $object_number 1 (local.get $lock)))
    (block $threw (result exnref)
      (try_table (catch_all_ref $threw)
        (local.set $result
          (call $apply_many (local.get $function)
            (array.new_fixed $arguments 1 (call $lock_take (local.get $number) (local.get $kinds))))))
      (call $host_lock_leave (local.get $number))
      (return (local.get $result)))
    ;; Nothing was changed, so the lock stays whole. If it was not taken, this does nothing.
    (call $host_lock_leave (local.get $number))
    (throw_ref))

  ;; `Lock.change`. The function gets a cell with the value.
  (func (export "lock_change")
    (param $lock (ref $object_number)) (param $function (ref $function)) (param $kinds (ref $kinds)) (result eqref)
    (local $number i64) (local $cell (ref $ref)) (local $result eqref)
    (local.set $number (struct.get $object_number 1 (local.get $lock)))
    (block $threw (result exnref)
      (try_table (catch_all_ref $threw)
        (local.set $cell
          (struct.new $ref (call $lock_take (local.get $number) (local.get $kinds)) (i32.const 0)))
        (local.set $result
          (call $apply_many (local.get $function) (array.new_fixed $arguments 1 (local.get $cell))))
        (call $host_lock_change (local.get $number)
          (call $copied_out
            (array.new_fixed $arguments 1 (struct.get $ref $content (local.get $cell))) (local.get $kinds))))
      (return (local.get $result)))
    ;; If the lock was not taken, this does nothing.
    (call $host_lock_break (local.get $number))
    (throw_ref))

  ;; ---- For the host

  ;; `call_copied` as the outermost call, once no program is running any more. What it needs is kept here meanwhile. The
  ;; fourth result is what it returned, if it did.
  (global $kept_callee (mut (ref null struct)) (ref.null struct))
  (global $kept_code (mut (ref null array)) (ref.null array))
  (global $kept_result (mut eqref) (ref.null eq))
  (global $kept_kinds (mut (ref null array)) (ref.null array))
  (func $call_kept_copied (type $program)
    (global.set $kept_result
      (ref.cast (ref $string)
        (call $call_copied
          (ref.as_non_null (global.get $kept_callee))
          (ref.as_non_null (global.get $kept_code))
          (ref.as_non_null (global.get $kept_kinds))))))
  (elem declare func $call_kept_copied)
  (func (export "enter_copied") (param $callee (ref struct)) (param $code (ref array)) (param $kinds (ref array))
    (result i32 i32 i32 eqref)
    (local $result eqref)
    (global.set $kept_callee (local.get $callee))
    (global.set $kept_code (local.get $code))
    (global.set $kept_kinds (local.get $kinds))
    (global.set $kept_result (ref.null eq))
    (call $enter (ref.func $call_kept_copied))
    (local.set $result (global.get $kept_result))
    (global.set $kept_callee (ref.null struct))
    (global.set $kept_code (ref.null array))
    (global.set $kept_kinds (ref.null array))
    (global.set $kept_result (ref.null eq))
    (local.get $result))
)
