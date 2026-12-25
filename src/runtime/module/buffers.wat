;; SPDX-License-Identifier: Apache-2.0
;;
;; What programs with a `Buffer` need beside the runtime module. A module of its own, so that no other program has to
;; load it. Numbers and `bool` stand in the memory that all threads share, each in as many bytes as it needs; other
;; elements are references, which cannot be there, so they stand in an array.
;;
;; The first element decides, since all have the same type. So a generic function, which does not know the type, can use
;; each buffer. The kinds, `$kind` of a `$growing`:
;;
;;   0  references, or no element yet
;;   1  i8
;;   2  i16
;;   3  i32
;;   4  u8
;;   5  u16
;;   6  u32
;;   7  i64
;;   8  u64
;;   9  f32
;;   10 f64
;;   11 bool
(module
  ;; include: types.wat
  (import "memory" "memory" (memory 1 65536 shared))
  (import "memory" "take" (func $take (param i32) (result i32)))
  (import "memory" "room" (func $room (param i32) (result i32)))
  (import "memory" "give" (func $give (param i32)))
  (import "runtime" "countdown" (global $countdown (mut i32)))
  (import "runtime" "check" (func $check))
  (import "runtime" "apply_many" (func $apply_many (type $code_many)))

  ;; Counts for the next question for Ctrl-C, as in runtime.wat.
  (func $count
    (global.set $countdown (i32.sub (global.get $countdown) (i32.const 1)))
    (if (i32.eqz (global.get $countdown)) (then (call $check))))

  ;; The items of each buffer without references.
  (global $nothing (ref $slots) (array.new_fixed $slots 0))

  ;; The kind of the elements of a buffer that has $value.
  (func $kind_of (param $value eqref) (result i32)
    (if (ref.test (ref $box_i64) (local.get $value)) (then (return (i32.const 7))))
    (if (ref.test (ref $box_f64) (local.get $value)) (then (return (i32.const 10))))
    (if (ref.test (ref $box_u8) (local.get $value)) (then (return (i32.const 4))))
    (if (ref.test (ref $box_bool) (local.get $value)) (then (return (i32.const 11))))
    (if (ref.test (ref $box_i8) (local.get $value)) (then (return (i32.const 1))))
    (if (ref.test (ref $box_i16) (local.get $value)) (then (return (i32.const 2))))
    (if (ref.test (ref $box_i32) (local.get $value)) (then (return (i32.const 3))))
    (if (ref.test (ref $box_u16) (local.get $value)) (then (return (i32.const 5))))
    (if (ref.test (ref $box_u32) (local.get $value)) (then (return (i32.const 6))))
    (if (ref.test (ref $box_u64) (local.get $value)) (then (return (i32.const 8))))
    (if (ref.test (ref $box_f32) (local.get $value)) (then (return (i32.const 9))))
    (i32.const 0))

  ;; By how many bits an index of a kind is shifted. Two bits for each kind.
  (func $shift_of (param $kind i32) (result i32)
    (i32.and
      (i32.shr_u (i32.const 0x3be490) (i32.shl (local.get $kind) (i32.const 1)))
      (i32.const 3)))

  (func $load (param $kind i32) (param $address i32) (result eqref)
    (block $k11 (block $k10 (block $k9 (block $k8 (block $k7 (block $k6 (block $k5 (block $k4 (block $k3 (block $k2 (block $k1
      (br_table $k1 $k2 $k3 $k4 $k5 $k6 $k7 $k8 $k9 $k10 $k11 $k11 (i32.sub (local.get $kind) (i32.const 1))))
    (return (struct.new $box_i8 (i32.load8_s (local.get $address)))))
    (return (struct.new $box_i16 (i32.load16_s (local.get $address)))))
    (return (struct.new $box_i32 (i32.load (local.get $address)))))
    (return (struct.new $box_u8 (i32.load8_u (local.get $address)))))
    (return (struct.new $box_u16 (i32.load16_u (local.get $address)))))
    (return (struct.new $box_u32 (i32.load (local.get $address)))))
    (return (struct.new $box_i64 (i64.load (local.get $address)))))
    (return (struct.new $box_u64 (i64.load (local.get $address)))))
    (return (struct.new $box_f32 (f32.load (local.get $address)))))
    (return (struct.new $box_f64 (f64.load (local.get $address)))))
    (return (struct.new $box_bool (i32.load8_u (local.get $address)))))

  (func $store (param $kind i32) (param $address i32) (param $value eqref)
    (block $k11 (block $k10 (block $k9 (block $k8 (block $k7 (block $k6 (block $k5 (block $k4 (block $k3 (block $k2 (block $k1
      (br_table $k1 $k2 $k3 $k4 $k5 $k6 $k7 $k8 $k9 $k10 $k11 $k11 (i32.sub (local.get $kind) (i32.const 1))))
    (i32.store8 (local.get $address) (struct.get $box_i8 0 (ref.cast (ref $box_i8) (local.get $value)))) (return))
    (i32.store16 (local.get $address) (struct.get $box_i16 0 (ref.cast (ref $box_i16) (local.get $value)))) (return))
    (i32.store (local.get $address) (struct.get $box_i32 0 (ref.cast (ref $box_i32) (local.get $value)))) (return))
    (i32.store8 (local.get $address) (struct.get $box_u8 0 (ref.cast (ref $box_u8) (local.get $value)))) (return))
    (i32.store16 (local.get $address) (struct.get $box_u16 0 (ref.cast (ref $box_u16) (local.get $value)))) (return))
    (i32.store (local.get $address) (struct.get $box_u32 0 (ref.cast (ref $box_u32) (local.get $value)))) (return))
    (i64.store (local.get $address) (struct.get $box_i64 0 (ref.cast (ref $box_i64) (local.get $value)))) (return))
    (i64.store (local.get $address) (struct.get $box_u64 0 (ref.cast (ref $box_u64) (local.get $value)))) (return))
    (f32.store (local.get $address) (struct.get $box_f32 0 (ref.cast (ref $box_f32) (local.get $value)))) (return))
    (f64.store (local.get $address) (struct.get $box_f64 0 (ref.cast (ref $box_f64) (local.get $value)))) (return))
    (i32.store8 (local.get $address) (struct.get $box_bool 0 (ref.cast (ref $box_bool) (local.get $value)))) (return))

  ;; Ends the program as an array does that is too large.
  (func $too_large (result (ref $slots))
    (array.new_default $slots (i32.const -1)))

  ;; $length empty places, or the end of the program if there cannot be so many.
  (func $new_slots (param $length i64) (result (ref $slots))
    (if (i64.gt_u (local.get $length) (i64.const 0xffffffff)) (then (return (call $too_large))))
    (array.new_default $slots (i32.wrap_i64 (local.get $length))))

  ;; A block for $length elements, or the end of the program if there cannot be so many.
  (func $new_block (param $length i64) (param $kind i32) (result i32)
    (local $address i32)
    (if (i64.le_u (local.get $length) (i64.const 0x7ffffff8))
      (then
        (local.set $length (i64.shl (local.get $length) (i64.extend_i32_u (call $shift_of (local.get $kind)))))
        (if (i64.le_u (local.get $length) (i64.const 0x7ffffff8))
          (then (local.set $address (call $take (i32.wrap_i64 (local.get $length))))))))
    (if (i32.eqz (local.get $address)) (then (drop (call $too_large))))
    (local.get $address))

  (func $address_of (param $buffer (ref $growing)) (param $index i32) (result i32)
    (i32.add
      (struct.get $growing $address (local.get $buffer))
      (i32.shl (local.get $index) (call $shift_of (struct.get $growing $kind (local.get $buffer))))))

  ;; One that a function changes comes in a `ref`, as each argument with `mut`.
  (func $growing_in (param $ref (ref $ref)) (result (ref $growing))
    (ref.cast (ref $growing) (struct.get $ref $content (local.get $ref))))

  (func (export "make") (param $length i64) (param $value eqref) (result (ref $growing))
    (local $items (ref $slots)) (local $kind i32) (local $address i32) (local $count i32) (local $done i32) (local $bytes i32)
    (if (i64.le_s (local.get $length) (i64.const 0))
      (then (return (struct.new $growing (global.get $nothing) (i32.const 0) (i32.const 0) (i32.const 0)))))
    (local.set $count (i32.wrap_i64 (local.get $length)))
    (local.set $kind (call $kind_of (local.get $value)))
    (if (i32.eqz (local.get $kind))
      (then
        (local.set $items (call $new_slots (local.get $length)))
        (array.fill $slots (local.get $items) (i32.const 0) (local.get $value) (local.get $count))
        (return (struct.new $growing (local.get $items) (local.get $count) (i32.const 0) (i32.const 0)))))
    (local.set $address (call $new_block (local.get $length) (local.get $kind)))
    (call $store (local.get $kind) (local.get $address) (local.get $value))
    ;; What is there already is copied behind itself.
    (local.set $done (i32.shl (i32.const 1) (call $shift_of (local.get $kind))))
    (local.set $bytes (i32.shl (local.get $count) (call $shift_of (local.get $kind))))
    (block $end
      (loop $next
        (br_if $end (i32.ge_u (local.get $done) (local.get $bytes)))
        (memory.copy
          (i32.add (local.get $address) (local.get $done))
          (local.get $address)
          (select
            (local.get $done)
            (i32.sub (local.get $bytes) (local.get $done))
            (i32.le_u (local.get $done) (i32.sub (local.get $bytes) (local.get $done)))))
        (local.set $done (i32.shl (local.get $done) (i32.const 1)))
        (br $next)))
    (struct.new $growing (global.get $nothing) (local.get $count) (local.get $kind) (local.get $address)))

  ;; Makes room for one more element of a kind.
  (func $grow (param $buffer (ref $growing)) (param $kind i32)
    (local $count i32) (local $length i64) (local $address i32) (local $old i32) (local $larger (ref $slots))
    (local.set $count (struct.get $growing $count (local.get $buffer)))
    (local.set $length (i64.add (i64.mul (i64.extend_i32_u (local.get $count)) (i64.const 2)) (i64.const 8)))
    (if (i32.eqz (local.get $kind))
      (then
        (local.set $larger (call $new_slots (local.get $length)))
        (array.copy $slots $slots
          (local.get $larger) (i32.const 0)
          (struct.get $growing $items (local.get $buffer)) (i32.const 0) (local.get $count))
        (struct.set $growing $items (local.get $buffer) (local.get $larger))
        (return)))
    (local.set $old (struct.get $growing $address (local.get $buffer)))
    (local.set $address (call $new_block (local.get $length) (local.get $kind)))
    (memory.copy
      (local.get $address) (local.get $old) (i32.shl (local.get $count) (call $shift_of (local.get $kind))))
    (struct.set $growing $address (local.get $buffer) (local.get $address))
    (struct.set $growing $kind (local.get $buffer) (local.get $kind))
    (if (local.get $old) (then (call $give (local.get $old)))))

  (func $add (param $buffer (ref $growing)) (param $value eqref)
    (local $count i32) (local $kind i32) (local $address i32)
    (local.set $count (struct.get $growing $count (local.get $buffer)))
    (local.set $kind (struct.get $growing $kind (local.get $buffer)))
    ;; An empty one without a block does not know its kind yet.
    (if (i32.eqz (i32.or (local.get $count) (local.get $kind)))
      (then (local.set $kind (call $kind_of (local.get $value)))))
    (if (i32.eqz (local.get $kind))
      (then
        (if (i32.eq (local.get $count) (array.len (struct.get $growing $items (local.get $buffer))))
          (then (call $grow (local.get $buffer) (i32.const 0))))
        (array.set $slots
          (struct.get $growing $items (local.get $buffer)) (local.get $count) (local.get $value)))
      (else
        (local.set $address (struct.get $growing $address (local.get $buffer)))
        (if (i32.eqz (local.get $address))
          (then (call $grow (local.get $buffer) (local.get $kind)))
          (else
            (if (i32.gt_u
                  (i32.shl (i32.add (local.get $count) (i32.const 1)) (call $shift_of (local.get $kind)))
                  (call $room (local.get $address)))
              (then (call $grow (local.get $buffer) (local.get $kind))))))
        (call $store (local.get $kind) (call $address_of (local.get $buffer) (local.get $count)) (local.get $value))))
    (struct.set $growing $count (local.get $buffer) (i32.add (local.get $count) (i32.const 1))))
  (func (export "append") (param $ref (ref $ref)) (param $value eqref)
    (call $add (call $growing_in (local.get $ref)) (local.get $value)))

  (func (export "of_list") (param $list (ref null $cell)) (result (ref $growing))
    (local $buffer (ref $growing))
    (local.set $buffer (struct.new $growing (global.get $nothing) (i32.const 0) (i32.const 0) (i32.const 0)))
    (block $end
      (loop $next
        (br_if $end (ref.is_null (local.get $list)))
        (call $count)
        (call $add (local.get $buffer) (struct.get $cell $head (local.get $list)))
        (local.set $list (struct.get $cell $tail (local.get $list)))
        (br $next)))
    (local.get $buffer))

  (func $item_at (param $buffer (ref $growing)) (param $index i32) (result eqref)
    (if (i32.eqz (struct.get $growing $kind (local.get $buffer)))
      (then (return (array.get $slots (struct.get $growing $items (local.get $buffer)) (local.get $index)))))
    (call $load
      (struct.get $growing $kind (local.get $buffer))
      (call $address_of (local.get $buffer) (local.get $index))))
  (func (export "item_at") (param $buffer (ref $growing)) (param $index i64) (result eqref)
    (call $item_at (local.get $buffer) (i32.wrap_i64 (local.get $index))))

  (func (export "to_list") (param $buffer (ref $growing)) (result (ref null $cell))
    (local $index i32) (local $list (ref null $cell))
    (local.set $index (struct.get $growing $count (local.get $buffer)))
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $index)))
        (call $count)
        (local.set $index (i32.sub (local.get $index) (i32.const 1)))
        (local.set $list (struct.new $cell (call $item_at (local.get $buffer) (local.get $index)) (local.get $list)))
        (br $next)))
    (local.get $list))

  (func (export "length") (param $buffer (ref $growing)) (result i64)
    (i64.extend_i32_u (struct.get $growing $count (local.get $buffer))))

  (func (export "put_at") (param $ref (ref $ref)) (param $index i64) (param $value eqref)
    (local $buffer (ref $growing))
    (local.set $buffer (call $growing_in (local.get $ref)))
    (if (struct.get $growing $kind (local.get $buffer))
      (then
        (call $store
          (struct.get $growing $kind (local.get $buffer))
          (call $address_of (local.get $buffer) (i32.wrap_i64 (local.get $index)))
          (local.get $value)))
      (else
        (array.set $slots
          (struct.get $growing $items (local.get $buffer)) (i32.wrap_i64 (local.get $index)) (local.get $value)))))

  (func (export "shorten") (param $ref (ref $ref))
    (local $buffer (ref $growing)) (local $last i32)
    (local.set $buffer (call $growing_in (local.get $ref)))
    (local.set $last (i32.sub (struct.get $growing $count (local.get $buffer)) (i32.const 1)))
    ;; Nothing else would free a reference.
    (if (i32.eqz (struct.get $growing $kind (local.get $buffer)))
      (then (array.set $slots (struct.get $growing $items (local.get $buffer)) (local.get $last) (ref.null eq))))
    (struct.set $growing $count (local.get $buffer) (local.get $last)))

  (func (export "free") (param $buffer (ref $growing))
    (local $address i32)
    (local.set $address (struct.get $growing $address (local.get $buffer)))
    ;; First of all it forgets the block, so that nothing can give it back twice.
    (struct.set $growing $address (local.get $buffer) (i32.const 0))
    (struct.set $growing $kind (local.get $buffer) (i32.const 0))
    (struct.set $growing $count (local.get $buffer) (i32.const 0))
    (struct.set $growing $items (local.get $buffer) (global.get $nothing))
    (if (local.get $address) (then (call $give (local.get $address)))))

  ;; ---- Bytes for the system, see File.read

  ;; Makes room for $most more bytes, and gives the address of the first of them.
  (func (export "reserve") (param $ref (ref $ref)) (param $most i64) (result i64)
    (local $buffer (ref $growing)) (local $count i32) (local $needed i64) (local $address i32) (local $old i32)
    (local.set $buffer (call $growing_in (local.get $ref)))
    (local.set $count (struct.get $growing $count (local.get $buffer)))
    (local.set $old (struct.get $growing $address (local.get $buffer)))
    (if (i64.gt_s (local.get $most) (i64.const 0))
      (then
        ;; Both are less than 2^31 before, or there cannot be so many anyway.
        (if (i64.gt_s (local.get $most) (i64.const 0x7ffffff8)) (then (drop (call $too_large))))
        (local.set $needed (i64.add (i64.extend_i32_u (local.get $count)) (local.get $most)))
        (if (i32.or
              (i32.eqz (local.get $old))
              (i64.gt_u (local.get $needed)
                (if (result i64) (local.get $old)
                  (then (i64.extend_i32_u (call $room (local.get $old))))
                  (else (i64.const 0)))))
          (then
            (local.set $address (call $new_block (local.get $needed) (i32.const 4)))
            (memory.copy (local.get $address) (local.get $old) (local.get $count))
            (struct.set $growing $address (local.get $buffer) (local.get $address))
            (struct.set $growing $kind (local.get $buffer) (i32.const 4))
            (if (local.get $old) (then (call $give (local.get $old))))))))
    (i64.extend_i32_u (i32.add (struct.get $growing $address (local.get $buffer)) (local.get $count))))

  (func (export "extend") (param $ref (ref $ref)) (param $more i64)
    (local $buffer (ref $growing))
    (local.set $buffer (call $growing_in (local.get $ref)))
    (struct.set $growing $count (local.get $buffer)
      (i32.add (struct.get $growing $count (local.get $buffer)) (i32.wrap_i64 (local.get $more)))))

  (func (export "address") (param $buffer (ref $growing)) (result i64)
    (i64.extend_i32_u (struct.get $growing $address (local.get $buffer))))

  ;; ---- Atomic
  ;;
  ;; One value of 8 bytes, whatever its type is. It looks like a buffer, so that it crosses to other threads in the same
  ;; way; its $count is -1. Nobody owns it, so its memory is never given back.

  (func $bits_of (param $value eqref) (result i64)
    (if (ref.test (ref $box_i64) (local.get $value))
      (then (return (struct.get $box_i64 0 (ref.cast (ref $box_i64) (local.get $value))))))
    (if (ref.test (ref $box_u64) (local.get $value))
      (then (return (struct.get $box_u64 0 (ref.cast (ref $box_u64) (local.get $value))))))
    (if (ref.test (ref $box_bool) (local.get $value))
      (then (return (i64.extend_i32_u (struct.get $box_bool 0 (ref.cast (ref $box_bool) (local.get $value)))))))
    (if (ref.test (ref $box_signed) (local.get $value))
      (then (return (i64.extend_i32_s (struct.get $box_signed 0 (ref.cast (ref $box_signed) (local.get $value)))))))
    (i64.extend_i32_u (struct.get $box_unsigned 0 (ref.cast (ref $box_unsigned) (local.get $value)))))

  (func $from_bits (param $kind i32) (param $bits i64) (result eqref)
    (block $k11 (block $k10 (block $k9 (block $k8 (block $k7 (block $k6 (block $k5 (block $k4 (block $k3 (block $k2 (block $k1
      (br_table $k1 $k2 $k3 $k4 $k5 $k6 $k7 $k8 $k9 $k10 $k11 $k11 (i32.sub (local.get $kind) (i32.const 1))))
    (return (struct.new $box_i8 (i32.wrap_i64 (local.get $bits)))))
    (return (struct.new $box_i16 (i32.wrap_i64 (local.get $bits)))))
    (return (struct.new $box_i32 (i32.wrap_i64 (local.get $bits)))))
    (return (struct.new $box_u8 (i32.wrap_i64 (local.get $bits)))))
    (return (struct.new $box_u16 (i32.wrap_i64 (local.get $bits)))))
    (return (struct.new $box_u32 (i32.wrap_i64 (local.get $bits)))))
    (return (struct.new $box_i64 (local.get $bits))))
    (return (struct.new $box_u64 (local.get $bits))))
    (unreachable))
    (unreachable))
    (return (struct.new $box_bool (i32.wrap_i64 (local.get $bits)))))

  (func (export "atomic_make") (param $value eqref) (result (ref $growing))
    (local $address i32)
    (local.set $address (call $new_block (i64.const 1) (i32.const 7)))
    (i64.atomic.store (local.get $address) (call $bits_of (local.get $value)))
    (struct.new $growing (global.get $nothing) (i32.const -1) (call $kind_of (local.get $value)) (local.get $address)))

  (func (export "atomic_get") (param $atomic (ref $growing)) (result eqref)
    (call $from_bits
      (struct.get $growing $kind (local.get $atomic))
      (i64.atomic.load (struct.get $growing $address (local.get $atomic)))))

  (func (export "atomic_set") (param $atomic (ref $growing)) (param $value eqref)
    (i64.atomic.store (struct.get $growing $address (local.get $atomic)) (call $bits_of (local.get $value))))

  (func (export "atomic_exchange") (param $atomic (ref $growing)) (param $value eqref) (result eqref)
    (call $from_bits
      (struct.get $growing $kind (local.get $atomic))
      (i64.atomic.rmw.xchg (struct.get $growing $address (local.get $atomic)) (call $bits_of (local.get $value)))))

  (func (export "atomic_replace") (param $atomic (ref $growing)) (param $old eqref) (param $new eqref) (result i32)
    (local $bits i64)
    (local.set $bits (call $bits_of (local.get $old)))
    (i64.eq
      (i64.atomic.rmw.cmpxchg
        (struct.get $growing $address (local.get $atomic)) (local.get $bits) (call $bits_of (local.get $new)))
      (local.get $bits)))

  (func (export "atomic_change") (param $atomic (ref $growing)) (param $function (ref $function)) (result eqref)
    (local $old i64) (local $new eqref)
    (loop $again
      (call $count)
      (local.set $old (i64.atomic.load (struct.get $growing $address (local.get $atomic))))
      (local.set $new
        (call $apply_many (local.get $function)
          (array.new_fixed $arguments 1
            (call $from_bits (struct.get $growing $kind (local.get $atomic)) (local.get $old)))))
      (br_if $again
        (i64.ne
          (i64.atomic.rmw.cmpxchg
            (struct.get $growing $address (local.get $atomic))
            (local.get $old)
            (call $bits_of (local.get $new)))
          (local.get $old))))
    (local.get $new))
)
