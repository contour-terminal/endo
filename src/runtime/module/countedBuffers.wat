;; SPDX-License-Identifier: Apache-2.0
;;
;; What programs with a `Buffer` need if their values are counted, see heap.wat and counted.wat. It does what buffers.wat
;; does for collected values.
;;
;; A buffer is an object without values:
;;
;;   slot 0  how many elements it has
;;   slot 1  the address of the block from memory.wat with the elements, or 0
;;   slot 2  what the elements are: bits 0 and 1 say by how many bits an index is shifted, bit 2 is set for signed
;;           integers, and bit 3 for values that can have users to count. The upper half is for how many elements the block
;;           has room, or 0 if nobody has asked yet
;;
;; An element takes as many bytes as its type needs, or 8 if it is no number. Outside of the block it is a slot, as
;; counted.wat has it. A buffer has one owner, who calls `free`, so nothing here has to end with the object.
;;
;; A buffer that a function changes comes itself and not in a `ref`, unlike other arguments with `mut`: it stays the same
;; object. All arguments are lent, only a new element is taken over.
(module
  ;; include: types.wat
  (import "memory" "memory" (memory 1 65536 shared))
  (import "memory" "take" (func $take (param i32) (result i32)))
  (import "memory" "room" (func $room (param i32) (result i32)))
  (import "memory" "give" (func $give (param i32)))
  (import "heap" "make" (func $make (param i32) (result i32)))
  (import "heap" "keep" (func $keep (param i32)))
  (import "heap" "release" (func $release (param i32)))
  (import "counted" "apply_1" (func $apply_1 (param i32 i64 i32) (result i64)))
  (import "runtime" "countdown" (global $countdown (mut i32)))
  (import "runtime" "check" (func $check))

  ;; Counts for the next question for Ctrl-C, as in runtime.wat.
  (func $count
    (global.set $countdown (i32.sub (global.get $countdown) (i32.const 1)))
    (if (i32.eqz (global.get $countdown)) (then (call $check))))

  ;; Ends the program as an array does that is too large.
  (func $too_large
    (drop (array.new_default $slots (i32.const -1))))

  ;; A block for $length elements, or the end of the program if there cannot be so many.
  (func $new_block (param $length i64) (param $elements i32) (result i32)
    (local $address i32)
    (if (i64.le_u (local.get $length) (i64.const 0x7ffffff8))
      (then
        (local.set $length
          (i64.shl (local.get $length) (i64.extend_i32_u (i32.and (local.get $elements) (i32.const 3)))))
        (if (i64.le_u (local.get $length) (i64.const 0x7ffffff8))
          (then (local.set $address (call $take (i32.wrap_i64 (local.get $length))))))))
    (if (i32.eqz (local.get $address)) (then (call $too_large)))
    (local.get $address))

  (func $new_buffer (param $length i32) (param $block i32) (param $elements i32) (result i32)
    (local $buffer i32)
    (local.set $buffer (call $make (i32.const 3)))
    (if (i32.eqz (local.get $buffer)) (then (unreachable)))
    (i64.store offset=8 (local.get $buffer) (i64.extend_i32_u (local.get $length)))
    (i64.store offset=16 (local.get $buffer) (i64.extend_i32_u (local.get $block)))
    (i64.store offset=24 (local.get $buffer) (i64.extend_i32_u (local.get $elements)))
    (local.get $buffer))

  (func $address_of (param $buffer i32) (param $index i32) (result i32)
    (i32.add
      (i32.load offset=16 (local.get $buffer))
      (i32.shl (local.get $index) (i32.and (i32.load offset=24 (local.get $buffer)) (i32.const 3)))))

  (func $load (param $elements i32) (param $address i32) (result i64)
    (block $signed4 (block $signed2 (block $signed1 (block $bytes8 (block $bytes4 (block $bytes2 (block $bytes1
      (br_table $bytes1 $bytes2 $bytes4 $bytes8 $signed1 $signed2 $signed4 $bytes8
        (i32.and (local.get $elements) (i32.const 7))))
    (return (i64.load8_u (local.get $address))))
    (return (i64.load16_u (local.get $address))))
    (return (i64.load32_u (local.get $address))))
    (return (i64.load (local.get $address))))
    (return (i64.load8_s (local.get $address))))
    (return (i64.load16_s (local.get $address))))
    (i64.load32_s (local.get $address)))

  (func $store (param $elements i32) (param $address i32) (param $value i64)
    (block $bytes8 (block $bytes4 (block $bytes2 (block $bytes1
      (br_table $bytes1 $bytes2 $bytes4 $bytes8 (i32.and (local.get $elements) (i32.const 3))))
    (i64.store8 (local.get $address) (local.get $value)) (return))
    (i64.store16 (local.get $address) (local.get $value)) (return))
    (i64.store32 (local.get $address) (local.get $value)) (return))
    (i64.store (local.get $address) (local.get $value)))

  ;; $value gets another user if the elements can have some.
  (func $keep_element (param $elements i32) (param $value i64)
    (if (i32.and (local.get $elements) (i32.const 8)) (then (call $keep (i32.wrap_i64 (local.get $value))))))
  (func $release_element (param $elements i32) (param $value i64)
    (if (i32.and (local.get $elements) (i32.const 8)) (then (call $release (i32.wrap_i64 (local.get $value))))))

  ;; $length times $value.
  (func (export "make") (param $length i64) (param $value i64) (param $elements i32) (result i32)
    (local $block i32) (local $done i32) (local $bytes i32) (local $object i32)
    (if (i64.le_s (local.get $length) (i64.const 0))
      (then
        (call $release_element (local.get $elements) (local.get $value))
        (return (call $new_buffer (i32.const 0) (i32.const 0) (local.get $elements)))))
    (local.set $block (call $new_block (local.get $length) (local.get $elements)))
    ;; It came with one user, and gets one for each of the other places.
    (local.set $object (i32.wrap_i64 (local.get $value)))
    (if (i32.and (i32.shr_u (local.get $elements) (i32.const 3)) (i32.ge_u (local.get $object) (i32.const 256)))
      (then
        (i32.store (local.get $object)
          (i32.add (i32.load (local.get $object)) (i32.sub (i32.wrap_i64 (local.get $length)) (i32.const 1))))))
    (call $store (local.get $elements) (local.get $block) (local.get $value))
    ;; What is there already is copied behind itself.
    (local.set $done (i32.shl (i32.const 1) (i32.and (local.get $elements) (i32.const 3))))
    (local.set $bytes (i32.shl (i32.wrap_i64 (local.get $length)) (i32.and (local.get $elements) (i32.const 3))))
    (block $end
      (loop $next
        (br_if $end (i32.ge_u (local.get $done) (local.get $bytes)))
        (memory.copy
          (i32.add (local.get $block) (local.get $done))
          (local.get $block)
          (select
            (local.get $done)
            (i32.sub (local.get $bytes) (local.get $done))
            (i32.le_u (local.get $done) (i32.sub (local.get $bytes) (local.get $done)))))
        (local.set $done (i32.shl (local.get $done) (i32.const 1)))
        (br $next)))
    (call $new_buffer (i32.wrap_i64 (local.get $length)) (local.get $block) (local.get $elements)))

  ;; Makes room for $needed elements in all, with $wanted places if there is not enough.
  (func $grow (param $buffer i32) (param $needed i64) (param $wanted i64)
    (local $old i32) (local $block i32) (local $elements i32) (local $shift i32)
    ;; Until there is a new block, so that nobody has to look whether this is right.
    (i32.store offset=28 (local.get $buffer) (i32.const 0))
    (local.set $old (i32.load offset=16 (local.get $buffer)))
    (local.set $elements (i32.load offset=24 (local.get $buffer)))
    (local.set $shift (i32.and (local.get $elements) (i32.const 3)))
    (if (local.get $old)
      (then
        (if (i64.le_u
              (i64.shl (local.get $needed) (i64.extend_i32_u (local.get $shift)))
              (i64.extend_i32_u (call $room (local.get $old))))
          (then
            (i32.store offset=28 (local.get $buffer) (i32.shr_u (call $room (local.get $old)) (local.get $shift)))
            (return)))))
    (local.set $block (call $new_block (local.get $wanted) (local.get $elements)))
    (memory.copy
      (local.get $block) (local.get $old) (i32.shl (i32.load offset=8 (local.get $buffer)) (local.get $shift)))
    (i32.store offset=16 (local.get $buffer) (local.get $block))
    (i32.store offset=28 (local.get $buffer) (i32.shr_u (call $room (local.get $block)) (local.get $shift)))
    (if (local.get $old) (then (call $give (local.get $old)))))

  (func $add (param $buffer i32) (param $value i64)
    (local $count i32)
    (local.set $count (i32.load offset=8 (local.get $buffer)))
    (if (i32.ge_u (local.get $count) (i32.load offset=28 (local.get $buffer)))
      (then
        (call $grow
          (local.get $buffer)
          (i64.add (i64.extend_i32_u (local.get $count)) (i64.const 1))
          (i64.add (i64.shl (i64.extend_i32_u (local.get $count)) (i64.const 1)) (i64.const 8)))))
    (call $store
      (i32.load offset=24 (local.get $buffer))
      (call $address_of (local.get $buffer) (local.get $count))
      (local.get $value))
    (i32.store offset=8 (local.get $buffer) (i32.add (local.get $count) (i32.const 1))))
  (func (export "append") (param $buffer i32) (param $value i64)
    (call $add (local.get $buffer) (local.get $value)))

  (func (export "of_list") (param $list i32) (param $elements i32) (result i32)
    (local $buffer i32)
    (local.set $buffer (call $new_buffer (i32.const 0) (i32.const 0) (local.get $elements)))
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $list)))
        (call $count)
        (call $keep_element (local.get $elements) (i64.load offset=8 (local.get $list)))
        (call $add (local.get $buffer) (i64.load offset=8 (local.get $list)))
        (local.set $list (i32.load offset=16 (local.get $list)))
        (br $next)))
    (local.get $buffer))

  ;; The element at $index, which there is, with another user.
  (func $item_at (param $buffer i32) (param $index i32) (result i64)
    (local $value i64)
    (local.set $value
      (call $load (i32.load offset=24 (local.get $buffer)) (call $address_of (local.get $buffer) (local.get $index))))
    (call $keep_element (i32.load offset=24 (local.get $buffer)) (local.get $value))
    (local.get $value))
  (func (export "item_at") (param $buffer i32) (param $index i64) (result i64)
    (call $item_at (local.get $buffer) (i32.wrap_i64 (local.get $index))))

  (func (export "to_list") (param $buffer i32) (result i32)
    (local $index i32) (local $list i32) (local $cell i32) (local $info i32)
    ;; A cell has two slots, of which the second always holds a value.
    (local.set $info
      (i32.or
        (i32.const 0x202)
        (i32.shl (i32.and (i32.load offset=24 (local.get $buffer)) (i32.const 8)) (i32.const 5))))
    (local.set $index (i32.load offset=8 (local.get $buffer)))
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $index)))
        (call $count)
        (local.set $index (i32.sub (local.get $index) (i32.const 1)))
        (local.set $cell (call $make (local.get $info)))
        (if (i32.eqz (local.get $cell)) (then (unreachable)))
        (i64.store offset=8 (local.get $cell) (call $item_at (local.get $buffer) (local.get $index)))
        (i64.store offset=16 (local.get $cell) (i64.extend_i32_u (local.get $list)))
        (local.set $list (local.get $cell))
        (br $next)))
    (local.get $list))

  (func (export "length") (param $buffer i32) (result i64)
    (i64.load32_u offset=8 (local.get $buffer)))

  ;; Replaces the element at $index, which there is.
  (func $put_at (export "put_at") (param $buffer i32) (param $index i64) (param $value i64)
    (local $elements i32) (local $address i32) (local $old i64)
    (local.set $elements (i32.load offset=24 (local.get $buffer)))
    (local.set $address (call $address_of (local.get $buffer) (i32.wrap_i64 (local.get $index))))
    (local.set $old (call $load (local.get $elements) (local.get $address)))
    (call $store (local.get $elements) (local.get $address) (local.get $value))
    (call $release_element (local.get $elements) (local.get $old)))

  ;; `Buffer.set` and `Buffer.swap` of Buffer.endo, which says what they do.
  (func (export "set") (param $buffer i32) (param $index i64) (param $value i64) (result i32)
    (if (i64.ge_u (local.get $index) (i64.load32_u offset=8 (local.get $buffer)))
      (then
        (call $release_element (i32.load offset=24 (local.get $buffer)) (local.get $value))
        (return (i32.const 0))))
    (call $put_at (local.get $buffer) (local.get $index) (local.get $value))
    (i32.const 1))
  (func (export "swap") (param $buffer i32) (param $first i64) (param $second i64) (result i32)
    (local $elements i32) (local $value i64)
    (if (i32.or
          (i64.ge_u (local.get $first) (i64.load32_u offset=8 (local.get $buffer)))
          (i64.ge_u (local.get $second) (i64.load32_u offset=8 (local.get $buffer))))
      (then (return (i32.const 0))))
    (local.set $elements (i32.load offset=24 (local.get $buffer)))
    (local.set $value
      (call $load (local.get $elements) (call $address_of (local.get $buffer) (i32.wrap_i64 (local.get $first)))))
    (call $store
      (local.get $elements)
      (call $address_of (local.get $buffer) (i32.wrap_i64 (local.get $first)))
      (call $load (local.get $elements) (call $address_of (local.get $buffer) (i32.wrap_i64 (local.get $second)))))
    (call $store
      (local.get $elements)
      (call $address_of (local.get $buffer) (i32.wrap_i64 (local.get $second)))
      (local.get $value))
    (i32.const 1))

  ;; Takes the last element out, which there is.
  (func (export "shorten") (param $buffer i32)
    (local $last i32) (local $elements i32)
    (local.set $elements (i32.load offset=24 (local.get $buffer)))
    (local.set $last (i32.sub (i32.load offset=8 (local.get $buffer)) (i32.const 1)))
    (i32.store offset=8 (local.get $buffer) (local.get $last))
    (call $release_element
      (local.get $elements)
      (call $load (local.get $elements) (call $address_of (local.get $buffer) (local.get $last)))))

  ;; Ends what it holds. Afterwards it is empty, so that nothing can give the block back twice.
  (func (export "free") (param $buffer i32)
    (local $block i32) (local $next i32) (local $end i32)
    (local.set $block (i32.load offset=16 (local.get $buffer)))
    (local.set $next (local.get $block))
    (local.set $end (call $address_of (local.get $buffer) (i32.load offset=8 (local.get $buffer))))
    (i32.store offset=8 (local.get $buffer) (i32.const 0))
    (i32.store offset=16 (local.get $buffer) (i32.const 0))
    (i32.store offset=28 (local.get $buffer) (i32.const 0))
    (if (i32.and (i32.load offset=24 (local.get $buffer)) (i32.const 8))
      (then
        (block $done
          (loop $again
            (br_if $done (i32.eq (local.get $next) (local.get $end)))
            (call $release (i32.load (local.get $next)))
            (local.set $next (i32.add (local.get $next) (i32.const 8)))
            (br $again)))))
    (if (local.get $block) (then (call $give (local.get $block)))))

  ;; ---- Bytes for the system, see File.read

  ;; Makes room for $most more bytes, and gives the address of the first of them.
  (func (export "reserve") (param $buffer i32) (param $most i64) (result i64)
    (local $needed i64)
    (if (i64.gt_s (local.get $most) (i64.const 0))
      (then
        ;; Both are less than 2^31 before, or there cannot be so many anyway.
        (if (i64.gt_s (local.get $most) (i64.const 0x7ffffff8)) (then (call $too_large)))
        (local.set $needed (i64.add (i64.load32_u offset=8 (local.get $buffer)) (local.get $most)))
        (call $grow (local.get $buffer) (local.get $needed) (local.get $needed))))
    (i64.extend_i32_u (call $address_of (local.get $buffer) (i32.load offset=8 (local.get $buffer)))))

  (func (export "extend") (param $buffer i32) (param $more i64)
    (i32.store offset=8 (local.get $buffer)
      (i32.add (i32.load offset=8 (local.get $buffer)) (i32.wrap_i64 (local.get $more)))))

  (func (export "address") (param $buffer i32) (result i64)
    (i64.load32_u offset=16 (local.get $buffer)))

  ;; ---- Atomic
  ;;
  ;; The address of one slot, as a number, whatever the type is: only numbers and `bool` can be in it. Nobody owns it, so its
  ;; memory is never given back.

  (func (export "atomic_make") (param $value i64) (result i64)
    (local $address i32)
    (local.set $address (call $new_block (i64.const 1) (i32.const 3)))
    (i64.atomic.store (local.get $address) (local.get $value))
    (i64.extend_i32_u (local.get $address)))

  (func (export "atomic_get") (param $atomic i64) (result i64)
    (i64.atomic.load (i32.wrap_i64 (local.get $atomic))))

  (func (export "atomic_set") (param $atomic i64) (param $value i64)
    (i64.atomic.store (i32.wrap_i64 (local.get $atomic)) (local.get $value)))

  (func (export "atomic_exchange") (param $atomic i64) (param $value i64) (result i64)
    (i64.atomic.rmw.xchg (i32.wrap_i64 (local.get $atomic)) (local.get $value)))

  (func (export "atomic_replace") (param $atomic i64) (param $old i64) (param $new i64) (result i32)
    (i64.eq
      (i64.atomic.rmw.cmpxchg (i32.wrap_i64 (local.get $atomic)) (local.get $old) (local.get $new))
      (local.get $old)))

  (func (export "atomic_change") (param $atomic i64) (param $function i32) (result i64)
    (local $old i64) (local $new i64)
    (loop $again
      (call $count)
      (local.set $old (i64.atomic.load (i32.wrap_i64 (local.get $atomic))))
      ;; The call takes over one user.
      (call $keep (local.get $function))
      (local.set $new (call $apply_1 (local.get $function) (local.get $old) (i32.const 0)))
      (br_if $again
        (i64.ne
          (i64.atomic.rmw.cmpxchg (i32.wrap_i64 (local.get $atomic)) (local.get $old) (local.get $new))
          (local.get $old))))
    (local.get $new))
)
