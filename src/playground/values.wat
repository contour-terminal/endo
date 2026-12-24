;; SPDX-License-Identifier: Apache-2.0
;;
;; Copies texts between the arrays of programs, which JavaScript cannot look into, and a memory, which it can.
(module
  ;; The same type as in runtime.wat: a type in a group of its own is one type in all modules.
  (type $string (array (mut i8)))

  (memory (export "memory") 1)

  ;; Makes the memory hold at least $size bytes.
  (func (export "reserve") (param $size i32)
    (local $missing i32)
    (local.set $missing
      (i32.sub
        (i32.shr_u (i32.add (local.get $size) (i32.const 65535)) (i32.const 16))
        (memory.size)))
    (if (i32.gt_s (local.get $missing) (i32.const 0))
      (then
        (if (i32.eq (memory.grow (local.get $missing)) (i32.const -1))
          (then (unreachable))))))

  (func (export "size") (param $text (ref array)) (result i32)
    (array.len (local.get $text)))

  ;; Copies a text to the memory at $to.
  (func (export "read") (param $text (ref array)) (param $to i32)
    (local $bytes (ref $string)) (local $index i32)
    (local.set $bytes (ref.cast (ref $string) (local.get $text)))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (array.len (local.get $bytes))))
        (i32.store8
          (i32.add (local.get $to) (local.get $index))
          (array.get_u $string (local.get $bytes) (local.get $index)))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next))))

  ;; Makes a text of $size bytes of the memory at $from.
  (func (export "make") (param $from i32) (param $size i32) (result (ref array))
    (local $bytes (ref $string)) (local $index i32)
    (local.set $bytes (array.new_default $string (local.get $size)))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (local.get $size)))
        (array.set $string (local.get $bytes) (local.get $index)
          (i32.load8_u (i32.add (local.get $from) (local.get $index))))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    (local.get $bytes)))
