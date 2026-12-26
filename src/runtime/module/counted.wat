;; SPDX-License-Identifier: Apache-2.0
;;
;; What generic code does with the values of heap.wat. Those do not say what they are, so each function here gets a
;; description of their type. No program uses it yet.
;;
;; A value whose type is not known takes 8 bytes: a signed integer with its sign in all higher bits, an unsigned one or a
;; `bool` with zeros there, the bits of a float, or a value of heap.wat.
;;
;; A description is in linear memory, for as long as the program runs. It has no users to count.
;;
;;   0          its kind:
;;                0  `unit`
;;                1  signed integers
;;                2  unsigned integers and `bool`
;;                3  f32
;;                4  f64
;;                5  texts: an object of `make_bytes`, the number of bytes in slot 0, and the bytes behind it
;;                6  lists: 0, or an object with the first element in slot 0 and the rest of the list in slot 1
;;                7  tuples, records and unions, `option` and `result` among them. An object, whose highest 8 bits of
;;                   the second word are the number of the case; or for a case without fields only that number
;;   4          of a list the description of its elements; of kind 7 how many cases it has
;;   8 + 4 * c  of kind 7 the address of what describes case c: the number of its fields, and then the description of
;;              each field
;;
;; Descriptions can go round in a circle, as those of a tree do.
(module
  (import "memory" "memory" (memory 1 65536 shared))
  (import "heap" "make" (func $make (param i32) (result i32)))
  (import "heap" "release" (func $release (param i32)))
  (import "runtime" "countdown" (global $countdown (mut i32)))
  (import "runtime" "check" (func $check))

  ;; Counts for the next question for Ctrl-C, as in runtime.wat.
  (func $count
    (global.set $countdown (i32.sub (global.get $countdown) (i32.const 1)))
    (if (i32.eqz (global.get $countdown)) (then (call $check))))

  ;; How the texts $left and $right compare by their bytes: below 0, 0 or above 0.
  (func $compare_texts (export "compare_texts") (param $left i32) (param $right i32) (result i32)
    (local $rest i32) (local $a i32) (local $b i32) (local $shorter i32)
    (local.set $a (i32.load offset=8 (local.get $left)))
    (local.set $b (i32.load offset=8 (local.get $right)))
    (local.set $shorter (i32.sub (i32.gt_u (local.get $a) (local.get $b)) (i32.lt_u (local.get $a) (local.get $b))))
    (local.set $rest (select (local.get $a) (local.get $b) (i32.lt_u (local.get $a) (local.get $b))))
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $rest)))
        (local.set $a (i32.load8_u offset=16 (local.get $left)))
        (local.set $b (i32.load8_u offset=16 (local.get $right)))
        (if (i32.ne (local.get $a) (local.get $b)) (then (return (i32.sub (local.get $a) (local.get $b)))))
        (local.set $left (i32.add (local.get $left) (i32.const 1)))
        (local.set $right (i32.add (local.get $right) (i32.const 1)))
        (local.set $rest (i32.sub (local.get $rest) (i32.const 1)))
        (br $next)))
    ;; One is the start of the other: the shorter one is less.
    (local.get $shorter))

  ;; The number of the case of a value of kind 7.
  (func $case_of (param $value i32) (result i32)
    (if (result i32) (i32.lt_u (local.get $value) (i32.const 256))
      (then (local.get $value))
      (else (i32.shr_u (i32.load offset=4 (local.get $value)) (i32.const 24)))))

  ;; Whether two values of a type are equal: 1 or 0. Both are lent. The program ends if there is no memory left.
  ;;
  ;; It does not call itself, since a value can be deep and the stack is not. What is still to be compared stands in
  ;; objects: a description, a value of each side, and the next such object, which alone counts as a value.
  (func (export "equal") (param $type i32) (param $left i64) (param $right i64) (result i32)
    (local $kind i32) (local $later i32) (local $new i32) (local $a i32) (local $b i32) (local $fields i32) (local $index i32)
    (block $different
      (loop $next
        (block $same
          (local.set $kind (i32.load (local.get $type)))
          (br_if $same (i32.eqz (local.get $kind)))
          (if (i32.lt_u (local.get $kind) (i32.const 3))
            (then
              (br_if $different (i64.ne (local.get $left) (local.get $right)))
              (br $same)))
          (if (i32.eq (local.get $kind) (i32.const 3))
            (then
              (br_if $different
                (f32.ne
                  (f32.reinterpret_i32 (i32.wrap_i64 (local.get $left)))
                  (f32.reinterpret_i32 (i32.wrap_i64 (local.get $right)))))
              (br $same)))
          (if (i32.eq (local.get $kind) (i32.const 4))
            (then
              (br_if $different (f64.ne (f64.reinterpret_i64 (local.get $left)) (f64.reinterpret_i64 (local.get $right))))
              (br $same)))
          (local.set $a (i32.wrap_i64 (local.get $left)))
          (local.set $b (i32.wrap_i64 (local.get $right)))
          (if (i32.eq (local.get $kind) (i32.const 5))
            (then
              (br_if $different (call $compare_texts (local.get $a) (local.get $b)))
              (br $same)))
          (call $count)
          (if (i32.eq (local.get $kind) (i32.const 6))
            (then
              (if (i32.or (i32.eqz (local.get $a)) (i32.eqz (local.get $b)))
                (then
                  (br_if $different (i32.or (local.get $a) (local.get $b)))
                  (br $same)))
              ;; The rest of the list, unless there is none.
              (if (i32.or (i32.load offset=16 (local.get $a)) (i32.load offset=16 (local.get $b)))
                (then
                  (local.set $new (call $make (i32.const 0x804)))
                  (if (i32.eqz (local.get $new)) (then (unreachable)))
                  (i32.store offset=8 (local.get $new) (local.get $type))
                  (i64.store offset=16 (local.get $new) (i64.load32_u offset=16 (local.get $a)))
                  (i64.store offset=24 (local.get $new) (i64.load32_u offset=16 (local.get $b)))
                  (i32.store offset=32 (local.get $new) (local.get $later))
                  (local.set $later (local.get $new))))
              (local.set $type (i32.load offset=4 (local.get $type)))
              (local.set $left (i64.load offset=8 (local.get $a)))
              (local.set $right (i64.load offset=8 (local.get $b)))
              (br $next)))
          (local.set $index (call $case_of (local.get $a)))
          (br_if $different (i32.ne (local.get $index) (call $case_of (local.get $b))))
          (br_if $same (i32.lt_u (local.get $a) (i32.const 256)))
          (local.set $fields (i32.load offset=8 (i32.add (local.get $type) (i32.shl (local.get $index) (i32.const 2)))))
          (local.set $index (i32.load (local.get $fields)))
          (br_if $same (i32.eqz (local.get $index)))
          ;; The last fields wait, and the first one is next.
          (loop $field
            (local.set $index (i32.sub (local.get $index) (i32.const 1)))
            (local.set $type
              (i32.load offset=4 (i32.add (local.get $fields) (i32.shl (local.get $index) (i32.const 2)))))
            (local.set $left (i64.load offset=8 (i32.add (local.get $a) (i32.shl (local.get $index) (i32.const 3)))))
            (local.set $right (i64.load offset=8 (i32.add (local.get $b) (i32.shl (local.get $index) (i32.const 3)))))
            (if (local.get $index)
              (then
                (local.set $new (call $make (i32.const 0x804)))
                (if (i32.eqz (local.get $new)) (then (unreachable)))
                (i32.store offset=8 (local.get $new) (local.get $type))
                (i64.store offset=16 (local.get $new) (local.get $left))
                (i64.store offset=24 (local.get $new) (local.get $right))
                (i32.store offset=32 (local.get $new) (local.get $later))
                (local.set $later (local.get $new))
                (br $field))))
          (br $next))
        (if (i32.eqz (local.get $later)) (then (return (i32.const 1))))
        ;; The first of what waits. Its next one is taken out before it is released.
        (local.set $new (local.get $later))
        (local.set $type (i32.load offset=8 (local.get $new)))
        (local.set $left (i64.load offset=16 (local.get $new)))
        (local.set $right (i64.load offset=24 (local.get $new)))
        (local.set $later (i32.load offset=32 (local.get $new)))
        (i32.store offset=32 (local.get $new) (i32.const 0))
        (call $release (local.get $new))
        (br $next)))
    (call $release (local.get $later))
    (i32.const 0))

  ;; How two values of a type with an order compare: 1 less, 2 equal, 4 greater, 0 none of them, as with nan. Both are
  ;; lent. The type is of the kinds 1 to 5.
  (func (export "order") (param $type i32) (param $left i64) (param $right i64) (result i32)
    (local $kind i32) (local $a f64) (local $b f64)
    (local.set $kind (i32.load (local.get $type)))
    (if (i32.eq (local.get $kind) (i32.const 5))
      (then
        (local.set $left
          (i64.extend_i32_s (call $compare_texts (i32.wrap_i64 (local.get $left)) (i32.wrap_i64 (local.get $right)))))
        (local.set $right (i64.const 0))))
    ;; With the highest bit turned, unsigned numbers are in the order of signed ones.
    (if (i32.eq (local.get $kind) (i32.const 2))
      (then
        (local.set $left (i64.xor (local.get $left) (i64.const 0x8000000000000000)))
        (local.set $right (i64.xor (local.get $right) (i64.const 0x8000000000000000)))))
    (if (i32.eq (i32.shr_u (i32.add (local.get $kind) (i32.const 1)) (i32.const 1)) (i32.const 2))
      (then
        (if (i32.eq (local.get $kind) (i32.const 3))
          (then
            (local.set $a (f64.promote_f32 (f32.reinterpret_i32 (i32.wrap_i64 (local.get $left)))))
            (local.set $b (f64.promote_f32 (f32.reinterpret_i32 (i32.wrap_i64 (local.get $right))))))
          (else
            (local.set $a (f64.reinterpret_i64 (local.get $left)))
            (local.set $b (f64.reinterpret_i64 (local.get $right)))))
        (return
          (i32.or
            (f64.lt (local.get $a) (local.get $b))
            (i32.or
              (i32.shl (f64.eq (local.get $a) (local.get $b)) (i32.const 1))
              (i32.shl (f64.gt (local.get $a) (local.get $b)) (i32.const 2)))))))
    (if (i32.or (i32.eqz (local.get $kind)) (i32.gt_u (local.get $kind) (i32.const 5))) (then (unreachable)))
    (i32.or
      (i64.lt_s (local.get $left) (local.get $right))
      (i32.or
        (i32.shl (i64.eq (local.get $left) (local.get $right)) (i32.const 1))
        (i32.shl (i64.gt_s (local.get $left) (local.get $right)) (i32.const 2)))))
)
