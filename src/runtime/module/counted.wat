;; SPDX-License-Identifier: Apache-2.0
;;
;; What generic code does with the values of heap.wat. Those do not say what they are, so each function here gets a
;; description of their type.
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
;;                5  texts: an object without values, the number of bytes in slot 0, and the bytes behind it
;;                6  lists: 0, or an object with the first element in slot 0 and the rest of the list in slot 1
;;                7  tuples, records and unions, `option` and `result` among them. An object, whose highest 8 bits of
;;                   the second word are the number of the case; or for a case without fields only that number
;;                8  what cannot be compared: a function value, which has the number of its code in slot 0 and then what
;;                   it keeps; a `ref` with its content in slot 0; and a `lazy`, see `force`
;;                9  bigints: as a text, whose bytes are 1 or 0 as an `i32`, for whether it is negative, and then its digits
;;                   as `$bigint` in types.wat has them
;;                10  buffers and `Atomic`: an object that holds only numbers. They cannot be compared either. A copy of
;;                   one for another thread has the same block
;;   4          of a list the description of its elements; of kind 7 how many cases it has
;;   8 + 4 * c  of kind 7 the address of what describes case c: the number of its fields, and then the description of
;;              each field
;;
;; Generated code keeps more in front of a description, which nothing here reads:
;;
;;   -80, -76 … -20  the descriptions of its parts, such as its type arguments, or 0
;;   -12        how elements of the type are in a buffer, see slot 2 in countedBuffers.wat
;;   -8         the number of the code that copies a value of the type into a collected one. It gets the description and
;;              the value, which it only looks at
;;   -4         the number of the code for the reverse
;;
;; Descriptions can go round in a circle, as those of a tree do.
(module
  ;; include: types.wat
  (import "memory" "memory" (memory 1 65536 shared))
  (import "memory" "room" (func $room (param i32) (result i32)))
  (import "heap" "make" (func $make (param i32) (result i32)))
  (import "heap" "make_bytes" (func $make_bytes (param i32) (result i32)))
  (import "heap" "keep" (func $keep (param i32)))
  (import "heap" "release" (func $release (param i32)))
  (import "heap" "objects" (global $objects (mut i32)))
  (import "runtime" "countdown" (global $countdown (mut i32)))
  (import "runtime" "check" (func $check))
  (import "runtime" "era" (global $era (mut i32)))
  (import "runtime" "looking" (global $looking (mut i32)))
  (import "runtime" "failure" (tag $failure (param i32 i32)))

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

  ;; The number of elements of $list, which it takes over.
  (func (export "length") (param $list i32) (result i64)
    (local $rest i32) (local $length i64)
    (local.set $rest (local.get $list))
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $rest)))
        (local.set $length (i64.add (local.get $length) (i64.const 1)))
        (local.set $rest (i32.load offset=16 (local.get $rest)))
        (br $next)))
    (call $release (local.get $list))
    (local.get $length))

  ;; The elements of $list in the opposite order. A cell that only this list has is used again.
  (func (export "turned") (param $list i32) (result i32)
    (local $behind i32) (local $rest i32) (local $cell i32) (local $info i32)
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $list)))
        (local.set $rest (i32.load offset=16 (local.get $list)))
        (local.set $cell (local.get $list))
        (if (i32.ne (i32.load (local.get $list)) (i32.const 1))
          (then
            (local.set $info (i32.load offset=4 (local.get $list)))
            (local.set $cell (call $make (local.get $info)))
            (if (i32.eqz (local.get $cell)) (then (unreachable)))
            (i64.store offset=8 (local.get $cell) (i64.load offset=8 (local.get $list)))
            (if (i32.and (local.get $info) (i32.const 0x100))
              (then (call $keep (i32.load offset=8 (local.get $list)))))
            (call $keep (local.get $rest))
            (call $release (local.get $list))))
        (i32.store offset=16 (local.get $cell) (local.get $behind))
        (local.set $behind (local.get $cell))
        (local.set $list (local.get $rest))
        (br $next)))
    (local.get $behind))

  ;; Room for $size bytes of a description, which stays as long as the program.
  (func $allocate (export "allocate") (param $size i32) (result i32)
    (local $address i32)
    (local.set $address (call $make_bytes (i32.add (local.get $size) (i32.const 8))))
    (if (i32.eqz (local.get $address)) (then (unreachable)))
    ;; It is no value that somebody could have forgotten to release.
    (global.set $objects (i32.sub (global.get $objects) (i32.const 1)))
    (i32.add (local.get $address) (i32.const 8)))

  ;; The description that `remember` has noted in the list $noted for the same parts, or 0.
  (func (export "find") (param $noted i32)
    (param $a i32) (param $b i32) (param $c i32) (param $d i32) (param $e i32) (param $f i32) (param $g i32) (param $h i32)
    (param $i i32) (param $j i32) (param $k i32) (param $l i32) (param $m i32) (param $n i32) (param $o i32) (param $p i32)
    (result i32)
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $noted)))
        (block $other
          (br_if $other (i32.ne (i32.load offset=8 (local.get $noted)) (local.get $a)))
          (br_if $other (i32.ne (i32.load offset=12 (local.get $noted)) (local.get $b)))
          (br_if $other (i32.ne (i32.load offset=16 (local.get $noted)) (local.get $c)))
          (br_if $other (i32.ne (i32.load offset=20 (local.get $noted)) (local.get $d)))
          (br_if $other (i32.ne (i32.load offset=24 (local.get $noted)) (local.get $e)))
          (br_if $other (i32.ne (i32.load offset=28 (local.get $noted)) (local.get $f)))
          (br_if $other (i32.ne (i32.load offset=32 (local.get $noted)) (local.get $g)))
          (br_if $other (i32.ne (i32.load offset=36 (local.get $noted)) (local.get $h)))
          (br_if $other (i32.ne (i32.load offset=40 (local.get $noted)) (local.get $i)))
          (br_if $other (i32.ne (i32.load offset=44 (local.get $noted)) (local.get $j)))
          (br_if $other (i32.ne (i32.load offset=48 (local.get $noted)) (local.get $k)))
          (br_if $other (i32.ne (i32.load offset=52 (local.get $noted)) (local.get $l)))
          (br_if $other (i32.ne (i32.load offset=56 (local.get $noted)) (local.get $m)))
          (br_if $other (i32.ne (i32.load offset=60 (local.get $noted)) (local.get $n)))
          (br_if $other (i32.ne (i32.load offset=64 (local.get $noted)) (local.get $o)))
          (br_if $other (i32.ne (i32.load offset=68 (local.get $noted)) (local.get $p)))
          (return (i32.load offset=4 (local.get $noted))))
        (local.set $noted (i32.load (local.get $noted)))
        (br $next)))
    (i32.const 0))

  ;; Notes a description with its parts. The result is the longer list.
  (func (export "remember") (param $noted i32) (param $type i32)
    (param $a i32) (param $b i32) (param $c i32) (param $d i32) (param $e i32) (param $f i32) (param $g i32) (param $h i32)
    (param $i i32) (param $j i32) (param $k i32) (param $l i32) (param $m i32) (param $n i32) (param $o i32) (param $p i32)
    (result i32)
    (local $entry i32)
    (local.set $entry (call $allocate (i32.const 72)))
    (i32.store (local.get $entry) (local.get $noted))
    (i32.store offset=4 (local.get $entry) (local.get $type))
    (i32.store offset=8 (local.get $entry) (local.get $a))
    (i32.store offset=12 (local.get $entry) (local.get $b))
    (i32.store offset=16 (local.get $entry) (local.get $c))
    (i32.store offset=20 (local.get $entry) (local.get $d))
    (i32.store offset=24 (local.get $entry) (local.get $e))
    (i32.store offset=28 (local.get $entry) (local.get $f))
    (i32.store offset=32 (local.get $entry) (local.get $g))
    (i32.store offset=36 (local.get $entry) (local.get $h))
    (i32.store offset=40 (local.get $entry) (local.get $i))
    (i32.store offset=44 (local.get $entry) (local.get $j))
    (i32.store offset=48 (local.get $entry) (local.get $k))
    (i32.store offset=52 (local.get $entry) (local.get $l))
    (i32.store offset=56 (local.get $entry) (local.get $m))
    (i32.store offset=60 (local.get $entry) (local.get $n))
    (i32.store offset=64 (local.get $entry) (local.get $o))
    (i32.store offset=68 (local.get $entry) (local.get $p))
    (local.get $entry))

  ;; The code of all function values. The first place is empty, so that 0 is no code.
  (table $functions (export "functions") 12 funcref)

  ;; A collected copy of $value, which stays as it is, by the code in front of the description of its type. For a debugger.
  (type $code_of_copy (func (param i32 i64) (result eqref)))
  (func (export "collected") (param $type i32) (param $value i64) (result eqref)
    (call_indirect $functions (type $code_of_copy)
      (local.get $type) (local.get $value)
      (i32.load (i32.sub (local.get $type) (i32.const 8)))))

  ;; Gives $code a place in the table. The result is its number.
  (func (export "register") (param $code funcref) (result i32)
    (local $number i32)
    (local.set $number (table.grow $functions (local.get $code) (i32.const 1)))
    (if (i32.eq (local.get $number) (i32.const -1)) (then (unreachable)))
    (local.get $number))

  ;; ---- Copies for other threads

  ;; A copy of $value for another thread, which owns it: nothing in it is used here as well. $value is lent. It needs no
  ;; stack, however deep the value is.
  ;;
  ;; What is left to do is in an object for bytes: first the copy itself, then a description and the address of a slot
  ;; for each value that still is the one of this thread.
  (func (export "copied") (param $type i32) (param $value i64) (result i64)
    (local $todo i32) (local $top i32) (local $larger i32) (local $place i32) (local $kind i32) (local $object i32)
    (local $info i32) (local $new i32) (local $size i32) (local $fields i32) (local $index i32) (local $field i32)
    (if (i32.lt_u (i32.load (local.get $type)) (i32.const 5)) (then (return (local.get $value))))
    (local.set $todo (call $make_bytes (i32.const 248)))
    (if (i32.eqz (local.get $todo)) (then (unreachable)))
    (i64.store offset=8 (local.get $todo) (local.get $value))
    (local.set $place (i32.add (local.get $todo) (i32.const 8)))
    (local.set $top (i32.const 16))
    (block $done
      (loop $next
        (call $count)
        (block $copied
          (local.set $object (i32.load (local.get $place)))
          (br_if $copied (i32.lt_u (local.get $object) (i32.const 256)))
          (local.set $kind (i32.load (local.get $type)))
          ;; The checker lets no function value, `ref` or `lazy` come here.
          (if (i32.eq (local.get $kind) (i32.const 8)) (then (unreachable)))
          (local.set $info (i32.load offset=4 (local.get $object)))
          (local.set $size (i32.shl (i32.and (local.get $info) (i32.const 255)) (i32.const 3)))
          (if (i32.eq (local.get $size) (i32.const 2040))
            (then
              (local.set $size (i32.sub (call $room (local.get $object)) (i32.const 8)))
              (local.set $new (call $make_bytes (local.get $size))))
            (else (local.set $new (call $make (local.get $info)))))
          (if (i32.eqz (local.get $new)) (then (unreachable)))
          (memory.copy
            (i32.add (local.get $new) (i32.const 8)) (i32.add (local.get $object) (i32.const 8)) (local.get $size))
          (i32.store (local.get $place) (local.get $new))
          ;; Room for 16 more, as an object has no more values.
          (if (i32.gt_u (i32.add (local.get $top) (i32.const 136)) (call $room (local.get $todo)))
            (then
              (local.set $larger (call $make_bytes (i32.shl (call $room (local.get $todo)) (i32.const 1))))
              (if (i32.eqz (local.get $larger)) (then (unreachable)))
              (memory.copy
                (i32.add (local.get $larger) (i32.const 8))
                (i32.add (local.get $todo) (i32.const 8))
                (i32.sub (local.get $top) (i32.const 8)))
              (call $release (local.get $todo))
              (local.set $todo (local.get $larger))))
          (if (i32.eq (local.get $kind) (i32.const 6))
            (then
              (local.set $field (i32.load offset=4 (local.get $type)))
              (if (i32.ge_u (i32.load (local.get $field)) (i32.const 5))
                (then
                  (i32.store (i32.add (local.get $todo) (local.get $top)) (local.get $field))
                  (i32.store offset=4
                    (i32.add (local.get $todo) (local.get $top)) (i32.add (local.get $new) (i32.const 8)))
                  (local.set $top (i32.add (local.get $top) (i32.const 8)))))
              ;; The rest is of the same type.
              (local.set $place (i32.add (local.get $new) (i32.const 16)))
              (br $next)))
          (br_if $copied (i32.ne (local.get $kind) (i32.const 7)))
          (local.set $fields
            (i32.load offset=8
              (i32.add
                (local.get $type) (i32.shl (i32.shr_u (local.get $info) (i32.const 24)) (i32.const 2)))))
          (local.set $index (i32.load (local.get $fields)))
          (loop $another
            (br_if $copied (i32.eqz (local.get $index)))
            (local.set $index (i32.sub (local.get $index) (i32.const 1)))
            (local.set $field
              (i32.load offset=4 (i32.add (local.get $fields) (i32.shl (local.get $index) (i32.const 2)))))
            (br_if $another (i32.lt_u (i32.load (local.get $field)) (i32.const 5)))
            (i32.store (i32.add (local.get $todo) (local.get $top)) (local.get $field))
            (i32.store offset=4
              (i32.add (local.get $todo) (local.get $top))
              (i32.add (i32.add (local.get $new) (i32.const 8)) (i32.shl (local.get $index) (i32.const 3))))
            (local.set $top (i32.add (local.get $top) (i32.const 8)))
            (br $another)))
        (br_if $done (i32.eq (local.get $top) (i32.const 16)))
        (local.set $top (i32.sub (local.get $top) (i32.const 8)))
        (local.set $type (i32.load (i32.add (local.get $todo) (local.get $top))))
        (local.set $place (i32.load offset=4 (i32.add (local.get $todo) (local.get $top))))
        (br $next)))
    (local.set $value (i64.load offset=8 (local.get $todo)))
    (call $release (local.get $todo))
    (local.get $value))

  ;; ---- Calls of function values
  ;;
  ;; The highest 8 bits of the second word of a function value are the number of arguments that it takes, at most 12. A call
  ;; with that many calls its code itself. All others come here: with fewer, the result is a function value that waits for
  ;; the rest, and with more, the function gets its arguments, and the function that it gives gets the rest. $values says
  ;; which arguments can have users to count, the first one in the lowest bit. All are taken over, the function as well.
  ;;
  ;; A function value that waits has the function in slot 1, the number of arguments that it has in slot 2, and those from
  ;; slot 3 on. The code of one that waits for N is at place N of the table.
  (type $code_of_1 (func (param i32 i64) (result i64)))
  (type $code_of_2 (func (param i32 i64 i64) (result i64)))
  (type $code_of_3 (func (param i32 i64 i64 i64) (result i64)))
  (type $code_of_4 (func (param i32 i64 i64 i64 i64) (result i64)))
  (type $code_of_5 (func (param i32 i64 i64 i64 i64 i64) (result i64)))
  (type $code_of_6 (func (param i32 i64 i64 i64 i64 i64 i64) (result i64)))
  (type $code_of_7 (func (param i32 i64 i64 i64 i64 i64 i64 i64) (result i64)))
  (type $code_of_8 (func (param i32 i64 i64 i64 i64 i64 i64 i64 i64) (result i64)))
  (type $code_of_9 (func (param i32 i64 i64 i64 i64 i64 i64 i64 i64 i64) (result i64)))
  (type $code_of_10 (func (param i32 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64) (result i64)))
  (type $code_of_11 (func (param i32 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64) (result i64)))
  (type $code_of_12 (func (param i32 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64) (result i64)))
  (elem (table $functions) (i32.const 1) func $waiting_1 $waiting_2 $waiting_3 $waiting_4 $waiting_5 $waiting_6 $waiting_7 $waiting_8 $waiting_9 $waiting_10 $waiting_11)

  (func $apply_1 (export "apply_1") (param $function i32) (param $a1 i64) (param $values i32)
    (result i64)
    (local $takes i32) (local $waiting i32)
    (local.set $takes (i32.load8_u offset=7 (local.get $function)))
    (if (i32.eq (local.get $takes) (i32.const 1))
      (then
        (return_call_indirect $functions (type $code_of_1)
          (local.get $function) (local.get $a1)
          (i32.load offset=8 (local.get $function)))))
    (local.set $waiting
      (call $new_waiting (local.get $function) (i32.const 1) (local.get $values)))
    (i64.store offset=32 (local.get $waiting) (local.get $a1))
    (i64.extend_i32_u (local.get $waiting)))

  (func $apply_2 (export "apply_2") (param $function i32) (param $a1 i64) (param $a2 i64) (param $values i32)
    (result i64)
    (local $takes i32) (local $waiting i32)
    (local.set $takes (i32.load8_u offset=7 (local.get $function)))
    (if (i32.eq (local.get $takes) (i32.const 1))
      (then
        (return_call $apply_1
          (i32.wrap_i64 (call_indirect $functions (type $code_of_1)
            (local.get $function) (local.get $a1)
            (i32.load offset=8 (local.get $function))))
          (local.get $a2)
          (i32.shr_u (local.get $values) (i32.const 1)))))
    (if (i32.eq (local.get $takes) (i32.const 2))
      (then
        (return_call_indirect $functions (type $code_of_2)
          (local.get $function) (local.get $a1) (local.get $a2)
          (i32.load offset=8 (local.get $function)))))
    (local.set $waiting
      (call $new_waiting (local.get $function) (i32.const 2) (local.get $values)))
    (i64.store offset=32 (local.get $waiting) (local.get $a1))
    (i64.store offset=40 (local.get $waiting) (local.get $a2))
    (i64.extend_i32_u (local.get $waiting)))

  (func $apply_3 (export "apply_3") (param $function i32) (param $a1 i64) (param $a2 i64) (param $a3 i64) (param $values i32)
    (result i64)
    (local $takes i32) (local $waiting i32)
    (local.set $takes (i32.load8_u offset=7 (local.get $function)))
    (if (i32.eq (local.get $takes) (i32.const 1))
      (then
        (return_call $apply_2
          (i32.wrap_i64 (call_indirect $functions (type $code_of_1)
            (local.get $function) (local.get $a1)
            (i32.load offset=8 (local.get $function))))
          (local.get $a2) (local.get $a3)
          (i32.shr_u (local.get $values) (i32.const 1)))))
    (if (i32.eq (local.get $takes) (i32.const 2))
      (then
        (return_call $apply_1
          (i32.wrap_i64 (call_indirect $functions (type $code_of_2)
            (local.get $function) (local.get $a1) (local.get $a2)
            (i32.load offset=8 (local.get $function))))
          (local.get $a3)
          (i32.shr_u (local.get $values) (i32.const 2)))))
    (if (i32.eq (local.get $takes) (i32.const 3))
      (then
        (return_call_indirect $functions (type $code_of_3)
          (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3)
          (i32.load offset=8 (local.get $function)))))
    (local.set $waiting
      (call $new_waiting (local.get $function) (i32.const 3) (local.get $values)))
    (i64.store offset=32 (local.get $waiting) (local.get $a1))
    (i64.store offset=40 (local.get $waiting) (local.get $a2))
    (i64.store offset=48 (local.get $waiting) (local.get $a3))
    (i64.extend_i32_u (local.get $waiting)))

  (func $apply_4 (export "apply_4") (param $function i32) (param $a1 i64) (param $a2 i64) (param $a3 i64) (param $a4 i64) (param $values i32)
    (result i64)
    (local $takes i32) (local $waiting i32)
    (local.set $takes (i32.load8_u offset=7 (local.get $function)))
    (if (i32.eq (local.get $takes) (i32.const 1))
      (then
        (return_call $apply_3
          (i32.wrap_i64 (call_indirect $functions (type $code_of_1)
            (local.get $function) (local.get $a1)
            (i32.load offset=8 (local.get $function))))
          (local.get $a2) (local.get $a3) (local.get $a4)
          (i32.shr_u (local.get $values) (i32.const 1)))))
    (if (i32.eq (local.get $takes) (i32.const 2))
      (then
        (return_call $apply_2
          (i32.wrap_i64 (call_indirect $functions (type $code_of_2)
            (local.get $function) (local.get $a1) (local.get $a2)
            (i32.load offset=8 (local.get $function))))
          (local.get $a3) (local.get $a4)
          (i32.shr_u (local.get $values) (i32.const 2)))))
    (if (i32.eq (local.get $takes) (i32.const 3))
      (then
        (return_call $apply_1
          (i32.wrap_i64 (call_indirect $functions (type $code_of_3)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3)
            (i32.load offset=8 (local.get $function))))
          (local.get $a4)
          (i32.shr_u (local.get $values) (i32.const 3)))))
    (if (i32.eq (local.get $takes) (i32.const 4))
      (then
        (return_call_indirect $functions (type $code_of_4)
          (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4)
          (i32.load offset=8 (local.get $function)))))
    (local.set $waiting
      (call $new_waiting (local.get $function) (i32.const 4) (local.get $values)))
    (i64.store offset=32 (local.get $waiting) (local.get $a1))
    (i64.store offset=40 (local.get $waiting) (local.get $a2))
    (i64.store offset=48 (local.get $waiting) (local.get $a3))
    (i64.store offset=56 (local.get $waiting) (local.get $a4))
    (i64.extend_i32_u (local.get $waiting)))

  (func $apply_5 (export "apply_5") (param $function i32) (param $a1 i64) (param $a2 i64) (param $a3 i64) (param $a4 i64) (param $a5 i64) (param $values i32)
    (result i64)
    (local $takes i32) (local $waiting i32)
    (local.set $takes (i32.load8_u offset=7 (local.get $function)))
    (if (i32.eq (local.get $takes) (i32.const 1))
      (then
        (return_call $apply_4
          (i32.wrap_i64 (call_indirect $functions (type $code_of_1)
            (local.get $function) (local.get $a1)
            (i32.load offset=8 (local.get $function))))
          (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5)
          (i32.shr_u (local.get $values) (i32.const 1)))))
    (if (i32.eq (local.get $takes) (i32.const 2))
      (then
        (return_call $apply_3
          (i32.wrap_i64 (call_indirect $functions (type $code_of_2)
            (local.get $function) (local.get $a1) (local.get $a2)
            (i32.load offset=8 (local.get $function))))
          (local.get $a3) (local.get $a4) (local.get $a5)
          (i32.shr_u (local.get $values) (i32.const 2)))))
    (if (i32.eq (local.get $takes) (i32.const 3))
      (then
        (return_call $apply_2
          (i32.wrap_i64 (call_indirect $functions (type $code_of_3)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3)
            (i32.load offset=8 (local.get $function))))
          (local.get $a4) (local.get $a5)
          (i32.shr_u (local.get $values) (i32.const 3)))))
    (if (i32.eq (local.get $takes) (i32.const 4))
      (then
        (return_call $apply_1
          (i32.wrap_i64 (call_indirect $functions (type $code_of_4)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4)
            (i32.load offset=8 (local.get $function))))
          (local.get $a5)
          (i32.shr_u (local.get $values) (i32.const 4)))))
    (if (i32.eq (local.get $takes) (i32.const 5))
      (then
        (return_call_indirect $functions (type $code_of_5)
          (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5)
          (i32.load offset=8 (local.get $function)))))
    (local.set $waiting
      (call $new_waiting (local.get $function) (i32.const 5) (local.get $values)))
    (i64.store offset=32 (local.get $waiting) (local.get $a1))
    (i64.store offset=40 (local.get $waiting) (local.get $a2))
    (i64.store offset=48 (local.get $waiting) (local.get $a3))
    (i64.store offset=56 (local.get $waiting) (local.get $a4))
    (i64.store offset=64 (local.get $waiting) (local.get $a5))
    (i64.extend_i32_u (local.get $waiting)))

  (func $apply_6 (export "apply_6") (param $function i32) (param $a1 i64) (param $a2 i64) (param $a3 i64) (param $a4 i64) (param $a5 i64) (param $a6 i64) (param $values i32)
    (result i64)
    (local $takes i32) (local $waiting i32)
    (local.set $takes (i32.load8_u offset=7 (local.get $function)))
    (if (i32.eq (local.get $takes) (i32.const 1))
      (then
        (return_call $apply_5
          (i32.wrap_i64 (call_indirect $functions (type $code_of_1)
            (local.get $function) (local.get $a1)
            (i32.load offset=8 (local.get $function))))
          (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6)
          (i32.shr_u (local.get $values) (i32.const 1)))))
    (if (i32.eq (local.get $takes) (i32.const 2))
      (then
        (return_call $apply_4
          (i32.wrap_i64 (call_indirect $functions (type $code_of_2)
            (local.get $function) (local.get $a1) (local.get $a2)
            (i32.load offset=8 (local.get $function))))
          (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6)
          (i32.shr_u (local.get $values) (i32.const 2)))))
    (if (i32.eq (local.get $takes) (i32.const 3))
      (then
        (return_call $apply_3
          (i32.wrap_i64 (call_indirect $functions (type $code_of_3)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3)
            (i32.load offset=8 (local.get $function))))
          (local.get $a4) (local.get $a5) (local.get $a6)
          (i32.shr_u (local.get $values) (i32.const 3)))))
    (if (i32.eq (local.get $takes) (i32.const 4))
      (then
        (return_call $apply_2
          (i32.wrap_i64 (call_indirect $functions (type $code_of_4)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4)
            (i32.load offset=8 (local.get $function))))
          (local.get $a5) (local.get $a6)
          (i32.shr_u (local.get $values) (i32.const 4)))))
    (if (i32.eq (local.get $takes) (i32.const 5))
      (then
        (return_call $apply_1
          (i32.wrap_i64 (call_indirect $functions (type $code_of_5)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5)
            (i32.load offset=8 (local.get $function))))
          (local.get $a6)
          (i32.shr_u (local.get $values) (i32.const 5)))))
    (if (i32.eq (local.get $takes) (i32.const 6))
      (then
        (return_call_indirect $functions (type $code_of_6)
          (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6)
          (i32.load offset=8 (local.get $function)))))
    (local.set $waiting
      (call $new_waiting (local.get $function) (i32.const 6) (local.get $values)))
    (i64.store offset=32 (local.get $waiting) (local.get $a1))
    (i64.store offset=40 (local.get $waiting) (local.get $a2))
    (i64.store offset=48 (local.get $waiting) (local.get $a3))
    (i64.store offset=56 (local.get $waiting) (local.get $a4))
    (i64.store offset=64 (local.get $waiting) (local.get $a5))
    (i64.store offset=72 (local.get $waiting) (local.get $a6))
    (i64.extend_i32_u (local.get $waiting)))

  (func $apply_7 (export "apply_7") (param $function i32) (param $a1 i64) (param $a2 i64) (param $a3 i64) (param $a4 i64) (param $a5 i64) (param $a6 i64) (param $a7 i64) (param $values i32)
    (result i64)
    (local $takes i32) (local $waiting i32)
    (local.set $takes (i32.load8_u offset=7 (local.get $function)))
    (if (i32.eq (local.get $takes) (i32.const 1))
      (then
        (return_call $apply_6
          (i32.wrap_i64 (call_indirect $functions (type $code_of_1)
            (local.get $function) (local.get $a1)
            (i32.load offset=8 (local.get $function))))
          (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7)
          (i32.shr_u (local.get $values) (i32.const 1)))))
    (if (i32.eq (local.get $takes) (i32.const 2))
      (then
        (return_call $apply_5
          (i32.wrap_i64 (call_indirect $functions (type $code_of_2)
            (local.get $function) (local.get $a1) (local.get $a2)
            (i32.load offset=8 (local.get $function))))
          (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7)
          (i32.shr_u (local.get $values) (i32.const 2)))))
    (if (i32.eq (local.get $takes) (i32.const 3))
      (then
        (return_call $apply_4
          (i32.wrap_i64 (call_indirect $functions (type $code_of_3)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3)
            (i32.load offset=8 (local.get $function))))
          (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7)
          (i32.shr_u (local.get $values) (i32.const 3)))))
    (if (i32.eq (local.get $takes) (i32.const 4))
      (then
        (return_call $apply_3
          (i32.wrap_i64 (call_indirect $functions (type $code_of_4)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4)
            (i32.load offset=8 (local.get $function))))
          (local.get $a5) (local.get $a6) (local.get $a7)
          (i32.shr_u (local.get $values) (i32.const 4)))))
    (if (i32.eq (local.get $takes) (i32.const 5))
      (then
        (return_call $apply_2
          (i32.wrap_i64 (call_indirect $functions (type $code_of_5)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5)
            (i32.load offset=8 (local.get $function))))
          (local.get $a6) (local.get $a7)
          (i32.shr_u (local.get $values) (i32.const 5)))))
    (if (i32.eq (local.get $takes) (i32.const 6))
      (then
        (return_call $apply_1
          (i32.wrap_i64 (call_indirect $functions (type $code_of_6)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6)
            (i32.load offset=8 (local.get $function))))
          (local.get $a7)
          (i32.shr_u (local.get $values) (i32.const 6)))))
    (if (i32.eq (local.get $takes) (i32.const 7))
      (then
        (return_call_indirect $functions (type $code_of_7)
          (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7)
          (i32.load offset=8 (local.get $function)))))
    (local.set $waiting
      (call $new_waiting (local.get $function) (i32.const 7) (local.get $values)))
    (i64.store offset=32 (local.get $waiting) (local.get $a1))
    (i64.store offset=40 (local.get $waiting) (local.get $a2))
    (i64.store offset=48 (local.get $waiting) (local.get $a3))
    (i64.store offset=56 (local.get $waiting) (local.get $a4))
    (i64.store offset=64 (local.get $waiting) (local.get $a5))
    (i64.store offset=72 (local.get $waiting) (local.get $a6))
    (i64.store offset=80 (local.get $waiting) (local.get $a7))
    (i64.extend_i32_u (local.get $waiting)))

  (func $apply_8 (export "apply_8") (param $function i32) (param $a1 i64) (param $a2 i64) (param $a3 i64) (param $a4 i64) (param $a5 i64) (param $a6 i64) (param $a7 i64) (param $a8 i64) (param $values i32)
    (result i64)
    (local $takes i32) (local $waiting i32)
    (local.set $takes (i32.load8_u offset=7 (local.get $function)))
    (if (i32.eq (local.get $takes) (i32.const 1))
      (then
        (return_call $apply_7
          (i32.wrap_i64 (call_indirect $functions (type $code_of_1)
            (local.get $function) (local.get $a1)
            (i32.load offset=8 (local.get $function))))
          (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8)
          (i32.shr_u (local.get $values) (i32.const 1)))))
    (if (i32.eq (local.get $takes) (i32.const 2))
      (then
        (return_call $apply_6
          (i32.wrap_i64 (call_indirect $functions (type $code_of_2)
            (local.get $function) (local.get $a1) (local.get $a2)
            (i32.load offset=8 (local.get $function))))
          (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8)
          (i32.shr_u (local.get $values) (i32.const 2)))))
    (if (i32.eq (local.get $takes) (i32.const 3))
      (then
        (return_call $apply_5
          (i32.wrap_i64 (call_indirect $functions (type $code_of_3)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3)
            (i32.load offset=8 (local.get $function))))
          (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8)
          (i32.shr_u (local.get $values) (i32.const 3)))))
    (if (i32.eq (local.get $takes) (i32.const 4))
      (then
        (return_call $apply_4
          (i32.wrap_i64 (call_indirect $functions (type $code_of_4)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4)
            (i32.load offset=8 (local.get $function))))
          (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8)
          (i32.shr_u (local.get $values) (i32.const 4)))))
    (if (i32.eq (local.get $takes) (i32.const 5))
      (then
        (return_call $apply_3
          (i32.wrap_i64 (call_indirect $functions (type $code_of_5)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5)
            (i32.load offset=8 (local.get $function))))
          (local.get $a6) (local.get $a7) (local.get $a8)
          (i32.shr_u (local.get $values) (i32.const 5)))))
    (if (i32.eq (local.get $takes) (i32.const 6))
      (then
        (return_call $apply_2
          (i32.wrap_i64 (call_indirect $functions (type $code_of_6)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6)
            (i32.load offset=8 (local.get $function))))
          (local.get $a7) (local.get $a8)
          (i32.shr_u (local.get $values) (i32.const 6)))))
    (if (i32.eq (local.get $takes) (i32.const 7))
      (then
        (return_call $apply_1
          (i32.wrap_i64 (call_indirect $functions (type $code_of_7)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7)
            (i32.load offset=8 (local.get $function))))
          (local.get $a8)
          (i32.shr_u (local.get $values) (i32.const 7)))))
    (if (i32.eq (local.get $takes) (i32.const 8))
      (then
        (return_call_indirect $functions (type $code_of_8)
          (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8)
          (i32.load offset=8 (local.get $function)))))
    (local.set $waiting
      (call $new_waiting (local.get $function) (i32.const 8) (local.get $values)))
    (i64.store offset=32 (local.get $waiting) (local.get $a1))
    (i64.store offset=40 (local.get $waiting) (local.get $a2))
    (i64.store offset=48 (local.get $waiting) (local.get $a3))
    (i64.store offset=56 (local.get $waiting) (local.get $a4))
    (i64.store offset=64 (local.get $waiting) (local.get $a5))
    (i64.store offset=72 (local.get $waiting) (local.get $a6))
    (i64.store offset=80 (local.get $waiting) (local.get $a7))
    (i64.store offset=88 (local.get $waiting) (local.get $a8))
    (i64.extend_i32_u (local.get $waiting)))

  (func $apply_9 (export "apply_9") (param $function i32) (param $a1 i64) (param $a2 i64) (param $a3 i64) (param $a4 i64) (param $a5 i64) (param $a6 i64) (param $a7 i64) (param $a8 i64) (param $a9 i64) (param $values i32)
    (result i64)
    (local $takes i32) (local $waiting i32)
    (local.set $takes (i32.load8_u offset=7 (local.get $function)))
    (if (i32.eq (local.get $takes) (i32.const 1))
      (then
        (return_call $apply_8
          (i32.wrap_i64 (call_indirect $functions (type $code_of_1)
            (local.get $function) (local.get $a1)
            (i32.load offset=8 (local.get $function))))
          (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9)
          (i32.shr_u (local.get $values) (i32.const 1)))))
    (if (i32.eq (local.get $takes) (i32.const 2))
      (then
        (return_call $apply_7
          (i32.wrap_i64 (call_indirect $functions (type $code_of_2)
            (local.get $function) (local.get $a1) (local.get $a2)
            (i32.load offset=8 (local.get $function))))
          (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9)
          (i32.shr_u (local.get $values) (i32.const 2)))))
    (if (i32.eq (local.get $takes) (i32.const 3))
      (then
        (return_call $apply_6
          (i32.wrap_i64 (call_indirect $functions (type $code_of_3)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3)
            (i32.load offset=8 (local.get $function))))
          (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9)
          (i32.shr_u (local.get $values) (i32.const 3)))))
    (if (i32.eq (local.get $takes) (i32.const 4))
      (then
        (return_call $apply_5
          (i32.wrap_i64 (call_indirect $functions (type $code_of_4)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4)
            (i32.load offset=8 (local.get $function))))
          (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9)
          (i32.shr_u (local.get $values) (i32.const 4)))))
    (if (i32.eq (local.get $takes) (i32.const 5))
      (then
        (return_call $apply_4
          (i32.wrap_i64 (call_indirect $functions (type $code_of_5)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5)
            (i32.load offset=8 (local.get $function))))
          (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9)
          (i32.shr_u (local.get $values) (i32.const 5)))))
    (if (i32.eq (local.get $takes) (i32.const 6))
      (then
        (return_call $apply_3
          (i32.wrap_i64 (call_indirect $functions (type $code_of_6)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6)
            (i32.load offset=8 (local.get $function))))
          (local.get $a7) (local.get $a8) (local.get $a9)
          (i32.shr_u (local.get $values) (i32.const 6)))))
    (if (i32.eq (local.get $takes) (i32.const 7))
      (then
        (return_call $apply_2
          (i32.wrap_i64 (call_indirect $functions (type $code_of_7)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7)
            (i32.load offset=8 (local.get $function))))
          (local.get $a8) (local.get $a9)
          (i32.shr_u (local.get $values) (i32.const 7)))))
    (if (i32.eq (local.get $takes) (i32.const 8))
      (then
        (return_call $apply_1
          (i32.wrap_i64 (call_indirect $functions (type $code_of_8)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8)
            (i32.load offset=8 (local.get $function))))
          (local.get $a9)
          (i32.shr_u (local.get $values) (i32.const 8)))))
    (if (i32.eq (local.get $takes) (i32.const 9))
      (then
        (return_call_indirect $functions (type $code_of_9)
          (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9)
          (i32.load offset=8 (local.get $function)))))
    (local.set $waiting
      (call $new_waiting (local.get $function) (i32.const 9) (local.get $values)))
    (i64.store offset=32 (local.get $waiting) (local.get $a1))
    (i64.store offset=40 (local.get $waiting) (local.get $a2))
    (i64.store offset=48 (local.get $waiting) (local.get $a3))
    (i64.store offset=56 (local.get $waiting) (local.get $a4))
    (i64.store offset=64 (local.get $waiting) (local.get $a5))
    (i64.store offset=72 (local.get $waiting) (local.get $a6))
    (i64.store offset=80 (local.get $waiting) (local.get $a7))
    (i64.store offset=88 (local.get $waiting) (local.get $a8))
    (i64.store offset=96 (local.get $waiting) (local.get $a9))
    (i64.extend_i32_u (local.get $waiting)))

  (func $apply_10 (export "apply_10") (param $function i32) (param $a1 i64) (param $a2 i64) (param $a3 i64) (param $a4 i64) (param $a5 i64) (param $a6 i64) (param $a7 i64) (param $a8 i64) (param $a9 i64) (param $a10 i64) (param $values i32)
    (result i64)
    (local $takes i32) (local $waiting i32)
    (local.set $takes (i32.load8_u offset=7 (local.get $function)))
    (if (i32.eq (local.get $takes) (i32.const 1))
      (then
        (return_call $apply_9
          (i32.wrap_i64 (call_indirect $functions (type $code_of_1)
            (local.get $function) (local.get $a1)
            (i32.load offset=8 (local.get $function))))
          (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10)
          (i32.shr_u (local.get $values) (i32.const 1)))))
    (if (i32.eq (local.get $takes) (i32.const 2))
      (then
        (return_call $apply_8
          (i32.wrap_i64 (call_indirect $functions (type $code_of_2)
            (local.get $function) (local.get $a1) (local.get $a2)
            (i32.load offset=8 (local.get $function))))
          (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10)
          (i32.shr_u (local.get $values) (i32.const 2)))))
    (if (i32.eq (local.get $takes) (i32.const 3))
      (then
        (return_call $apply_7
          (i32.wrap_i64 (call_indirect $functions (type $code_of_3)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3)
            (i32.load offset=8 (local.get $function))))
          (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10)
          (i32.shr_u (local.get $values) (i32.const 3)))))
    (if (i32.eq (local.get $takes) (i32.const 4))
      (then
        (return_call $apply_6
          (i32.wrap_i64 (call_indirect $functions (type $code_of_4)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4)
            (i32.load offset=8 (local.get $function))))
          (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10)
          (i32.shr_u (local.get $values) (i32.const 4)))))
    (if (i32.eq (local.get $takes) (i32.const 5))
      (then
        (return_call $apply_5
          (i32.wrap_i64 (call_indirect $functions (type $code_of_5)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5)
            (i32.load offset=8 (local.get $function))))
          (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10)
          (i32.shr_u (local.get $values) (i32.const 5)))))
    (if (i32.eq (local.get $takes) (i32.const 6))
      (then
        (return_call $apply_4
          (i32.wrap_i64 (call_indirect $functions (type $code_of_6)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6)
            (i32.load offset=8 (local.get $function))))
          (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10)
          (i32.shr_u (local.get $values) (i32.const 6)))))
    (if (i32.eq (local.get $takes) (i32.const 7))
      (then
        (return_call $apply_3
          (i32.wrap_i64 (call_indirect $functions (type $code_of_7)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7)
            (i32.load offset=8 (local.get $function))))
          (local.get $a8) (local.get $a9) (local.get $a10)
          (i32.shr_u (local.get $values) (i32.const 7)))))
    (if (i32.eq (local.get $takes) (i32.const 8))
      (then
        (return_call $apply_2
          (i32.wrap_i64 (call_indirect $functions (type $code_of_8)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8)
            (i32.load offset=8 (local.get $function))))
          (local.get $a9) (local.get $a10)
          (i32.shr_u (local.get $values) (i32.const 8)))))
    (if (i32.eq (local.get $takes) (i32.const 9))
      (then
        (return_call $apply_1
          (i32.wrap_i64 (call_indirect $functions (type $code_of_9)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9)
            (i32.load offset=8 (local.get $function))))
          (local.get $a10)
          (i32.shr_u (local.get $values) (i32.const 9)))))
    (if (i32.eq (local.get $takes) (i32.const 10))
      (then
        (return_call_indirect $functions (type $code_of_10)
          (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10)
          (i32.load offset=8 (local.get $function)))))
    (local.set $waiting
      (call $new_waiting (local.get $function) (i32.const 10) (local.get $values)))
    (i64.store offset=32 (local.get $waiting) (local.get $a1))
    (i64.store offset=40 (local.get $waiting) (local.get $a2))
    (i64.store offset=48 (local.get $waiting) (local.get $a3))
    (i64.store offset=56 (local.get $waiting) (local.get $a4))
    (i64.store offset=64 (local.get $waiting) (local.get $a5))
    (i64.store offset=72 (local.get $waiting) (local.get $a6))
    (i64.store offset=80 (local.get $waiting) (local.get $a7))
    (i64.store offset=88 (local.get $waiting) (local.get $a8))
    (i64.store offset=96 (local.get $waiting) (local.get $a9))
    (i64.store offset=104 (local.get $waiting) (local.get $a10))
    (i64.extend_i32_u (local.get $waiting)))

  (func $apply_11 (export "apply_11") (param $function i32) (param $a1 i64) (param $a2 i64) (param $a3 i64) (param $a4 i64) (param $a5 i64) (param $a6 i64) (param $a7 i64) (param $a8 i64) (param $a9 i64) (param $a10 i64) (param $a11 i64) (param $values i32)
    (result i64)
    (local $takes i32) (local $waiting i32)
    (local.set $takes (i32.load8_u offset=7 (local.get $function)))
    (if (i32.eq (local.get $takes) (i32.const 1))
      (then
        (return_call $apply_10
          (i32.wrap_i64 (call_indirect $functions (type $code_of_1)
            (local.get $function) (local.get $a1)
            (i32.load offset=8 (local.get $function))))
          (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10) (local.get $a11)
          (i32.shr_u (local.get $values) (i32.const 1)))))
    (if (i32.eq (local.get $takes) (i32.const 2))
      (then
        (return_call $apply_9
          (i32.wrap_i64 (call_indirect $functions (type $code_of_2)
            (local.get $function) (local.get $a1) (local.get $a2)
            (i32.load offset=8 (local.get $function))))
          (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10) (local.get $a11)
          (i32.shr_u (local.get $values) (i32.const 2)))))
    (if (i32.eq (local.get $takes) (i32.const 3))
      (then
        (return_call $apply_8
          (i32.wrap_i64 (call_indirect $functions (type $code_of_3)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3)
            (i32.load offset=8 (local.get $function))))
          (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10) (local.get $a11)
          (i32.shr_u (local.get $values) (i32.const 3)))))
    (if (i32.eq (local.get $takes) (i32.const 4))
      (then
        (return_call $apply_7
          (i32.wrap_i64 (call_indirect $functions (type $code_of_4)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4)
            (i32.load offset=8 (local.get $function))))
          (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10) (local.get $a11)
          (i32.shr_u (local.get $values) (i32.const 4)))))
    (if (i32.eq (local.get $takes) (i32.const 5))
      (then
        (return_call $apply_6
          (i32.wrap_i64 (call_indirect $functions (type $code_of_5)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5)
            (i32.load offset=8 (local.get $function))))
          (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10) (local.get $a11)
          (i32.shr_u (local.get $values) (i32.const 5)))))
    (if (i32.eq (local.get $takes) (i32.const 6))
      (then
        (return_call $apply_5
          (i32.wrap_i64 (call_indirect $functions (type $code_of_6)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6)
            (i32.load offset=8 (local.get $function))))
          (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10) (local.get $a11)
          (i32.shr_u (local.get $values) (i32.const 6)))))
    (if (i32.eq (local.get $takes) (i32.const 7))
      (then
        (return_call $apply_4
          (i32.wrap_i64 (call_indirect $functions (type $code_of_7)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7)
            (i32.load offset=8 (local.get $function))))
          (local.get $a8) (local.get $a9) (local.get $a10) (local.get $a11)
          (i32.shr_u (local.get $values) (i32.const 7)))))
    (if (i32.eq (local.get $takes) (i32.const 8))
      (then
        (return_call $apply_3
          (i32.wrap_i64 (call_indirect $functions (type $code_of_8)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8)
            (i32.load offset=8 (local.get $function))))
          (local.get $a9) (local.get $a10) (local.get $a11)
          (i32.shr_u (local.get $values) (i32.const 8)))))
    (if (i32.eq (local.get $takes) (i32.const 9))
      (then
        (return_call $apply_2
          (i32.wrap_i64 (call_indirect $functions (type $code_of_9)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9)
            (i32.load offset=8 (local.get $function))))
          (local.get $a10) (local.get $a11)
          (i32.shr_u (local.get $values) (i32.const 9)))))
    (if (i32.eq (local.get $takes) (i32.const 10))
      (then
        (return_call $apply_1
          (i32.wrap_i64 (call_indirect $functions (type $code_of_10)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10)
            (i32.load offset=8 (local.get $function))))
          (local.get $a11)
          (i32.shr_u (local.get $values) (i32.const 10)))))
    (if (i32.eq (local.get $takes) (i32.const 11))
      (then
        (return_call_indirect $functions (type $code_of_11)
          (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10) (local.get $a11)
          (i32.load offset=8 (local.get $function)))))
    (local.set $waiting
      (call $new_waiting (local.get $function) (i32.const 11) (local.get $values)))
    (i64.store offset=32 (local.get $waiting) (local.get $a1))
    (i64.store offset=40 (local.get $waiting) (local.get $a2))
    (i64.store offset=48 (local.get $waiting) (local.get $a3))
    (i64.store offset=56 (local.get $waiting) (local.get $a4))
    (i64.store offset=64 (local.get $waiting) (local.get $a5))
    (i64.store offset=72 (local.get $waiting) (local.get $a6))
    (i64.store offset=80 (local.get $waiting) (local.get $a7))
    (i64.store offset=88 (local.get $waiting) (local.get $a8))
    (i64.store offset=96 (local.get $waiting) (local.get $a9))
    (i64.store offset=104 (local.get $waiting) (local.get $a10))
    (i64.store offset=112 (local.get $waiting) (local.get $a11))
    (i64.extend_i32_u (local.get $waiting)))

  (func $apply_12 (export "apply_12") (param $function i32) (param $a1 i64) (param $a2 i64) (param $a3 i64) (param $a4 i64) (param $a5 i64) (param $a6 i64) (param $a7 i64) (param $a8 i64) (param $a9 i64) (param $a10 i64) (param $a11 i64) (param $a12 i64) (param $values i32)
    (result i64)
    (local $takes i32)
    (local.set $takes (i32.load8_u offset=7 (local.get $function)))
    (if (i32.eq (local.get $takes) (i32.const 1))
      (then
        (return_call $apply_11
          (i32.wrap_i64 (call_indirect $functions (type $code_of_1)
            (local.get $function) (local.get $a1)
            (i32.load offset=8 (local.get $function))))
          (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10) (local.get $a11) (local.get $a12)
          (i32.shr_u (local.get $values) (i32.const 1)))))
    (if (i32.eq (local.get $takes) (i32.const 2))
      (then
        (return_call $apply_10
          (i32.wrap_i64 (call_indirect $functions (type $code_of_2)
            (local.get $function) (local.get $a1) (local.get $a2)
            (i32.load offset=8 (local.get $function))))
          (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10) (local.get $a11) (local.get $a12)
          (i32.shr_u (local.get $values) (i32.const 2)))))
    (if (i32.eq (local.get $takes) (i32.const 3))
      (then
        (return_call $apply_9
          (i32.wrap_i64 (call_indirect $functions (type $code_of_3)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3)
            (i32.load offset=8 (local.get $function))))
          (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10) (local.get $a11) (local.get $a12)
          (i32.shr_u (local.get $values) (i32.const 3)))))
    (if (i32.eq (local.get $takes) (i32.const 4))
      (then
        (return_call $apply_8
          (i32.wrap_i64 (call_indirect $functions (type $code_of_4)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4)
            (i32.load offset=8 (local.get $function))))
          (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10) (local.get $a11) (local.get $a12)
          (i32.shr_u (local.get $values) (i32.const 4)))))
    (if (i32.eq (local.get $takes) (i32.const 5))
      (then
        (return_call $apply_7
          (i32.wrap_i64 (call_indirect $functions (type $code_of_5)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5)
            (i32.load offset=8 (local.get $function))))
          (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10) (local.get $a11) (local.get $a12)
          (i32.shr_u (local.get $values) (i32.const 5)))))
    (if (i32.eq (local.get $takes) (i32.const 6))
      (then
        (return_call $apply_6
          (i32.wrap_i64 (call_indirect $functions (type $code_of_6)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6)
            (i32.load offset=8 (local.get $function))))
          (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10) (local.get $a11) (local.get $a12)
          (i32.shr_u (local.get $values) (i32.const 6)))))
    (if (i32.eq (local.get $takes) (i32.const 7))
      (then
        (return_call $apply_5
          (i32.wrap_i64 (call_indirect $functions (type $code_of_7)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7)
            (i32.load offset=8 (local.get $function))))
          (local.get $a8) (local.get $a9) (local.get $a10) (local.get $a11) (local.get $a12)
          (i32.shr_u (local.get $values) (i32.const 7)))))
    (if (i32.eq (local.get $takes) (i32.const 8))
      (then
        (return_call $apply_4
          (i32.wrap_i64 (call_indirect $functions (type $code_of_8)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8)
            (i32.load offset=8 (local.get $function))))
          (local.get $a9) (local.get $a10) (local.get $a11) (local.get $a12)
          (i32.shr_u (local.get $values) (i32.const 8)))))
    (if (i32.eq (local.get $takes) (i32.const 9))
      (then
        (return_call $apply_3
          (i32.wrap_i64 (call_indirect $functions (type $code_of_9)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9)
            (i32.load offset=8 (local.get $function))))
          (local.get $a10) (local.get $a11) (local.get $a12)
          (i32.shr_u (local.get $values) (i32.const 9)))))
    (if (i32.eq (local.get $takes) (i32.const 10))
      (then
        (return_call $apply_2
          (i32.wrap_i64 (call_indirect $functions (type $code_of_10)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10)
            (i32.load offset=8 (local.get $function))))
          (local.get $a11) (local.get $a12)
          (i32.shr_u (local.get $values) (i32.const 10)))))
    (if (i32.eq (local.get $takes) (i32.const 11))
      (then
        (return_call $apply_1
          (i32.wrap_i64 (call_indirect $functions (type $code_of_11)
            (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10) (local.get $a11)
            (i32.load offset=8 (local.get $function))))
          (local.get $a12)
          (i32.shr_u (local.get $values) (i32.const 11)))))
    (if (i32.eq (local.get $takes) (i32.const 12))
      (then
        (return_call_indirect $functions (type $code_of_12)
          (local.get $function) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10) (local.get $a11) (local.get $a12)
          (i32.load offset=8 (local.get $function)))))
    (unreachable))

  ;; One that has got $given arguments, which the caller stores.
  (func $new_waiting (param $function i32) (param $given i32) (param $values i32) (result i32)
    (local $waiting i32) (local $rest i32)
    (local.set $rest (i32.sub (i32.load8_u offset=7 (local.get $function)) (local.get $given)))
    (local.set $waiting
      (call $make
        (i32.or
          (i32.or (i32.add (local.get $given) (i32.const 3)) (i32.const 0x200))
          (i32.or
            (i32.shl (local.get $values) (i32.const 11))
            (i32.shl (local.get $rest) (i32.const 24))))))
    (if (i32.eqz (local.get $waiting)) (then (unreachable)))
    (i64.store offset=8 (local.get $waiting) (i64.extend_i32_u (local.get $rest)))
    (i64.store offset=16 (local.get $waiting) (i64.extend_i32_u (local.get $function)))
    (i64.store offset=24 (local.get $waiting) (i64.extend_i32_u (local.get $given)))
    (local.get $waiting))

  ;; Argument $index of $waiting, from 0, with another user.
  (func $given (param $waiting i32) (param $index i32) (result i64)
    (local $value i64)
    (local.set $value
      (i64.load offset=32 (i32.add (local.get $waiting) (i32.shl (local.get $index) (i32.const 3)))))
    (if (i32.and
          (i32.shr_u (i32.load offset=4 (local.get $waiting)) (i32.add (local.get $index) (i32.const 11)))
          (i32.const 1))
      (then (call $keep (i32.wrap_i64 (local.get $value)))))
    (local.get $value))

  (func $waiting_1 (type $code_of_1) (param $self i32) (param $a1 i64) (result i64)
    (local $function i32) (local $has i32) (local $g1 i64) (local $g2 i64) (local $g3 i64) (local $g4 i64) (local $g5 i64) (local $g6 i64) (local $g7 i64) (local $g8 i64) (local $g9 i64) (local $g10 i64) (local $g11 i64)
    (local.set $function (i32.load offset=16 (local.get $self)))
    (local.set $has (i32.load offset=24 (local.get $self)))
    (call $keep (local.get $function))
    (local.set $g1 (call $given (local.get $self) (i32.const 0)))
    (if (i32.eq (local.get $has) (i32.const 1))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_2)
          (local.get $function) (local.get $g1) (local.get $a1)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g2 (call $given (local.get $self) (i32.const 1)))
    (if (i32.eq (local.get $has) (i32.const 2))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_3)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $a1)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g3 (call $given (local.get $self) (i32.const 2)))
    (if (i32.eq (local.get $has) (i32.const 3))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_4)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $a1)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g4 (call $given (local.get $self) (i32.const 3)))
    (if (i32.eq (local.get $has) (i32.const 4))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_5)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $a1)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g5 (call $given (local.get $self) (i32.const 4)))
    (if (i32.eq (local.get $has) (i32.const 5))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_6)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $a1)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g6 (call $given (local.get $self) (i32.const 5)))
    (if (i32.eq (local.get $has) (i32.const 6))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_7)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $g6) (local.get $a1)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g7 (call $given (local.get $self) (i32.const 6)))
    (if (i32.eq (local.get $has) (i32.const 7))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_8)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $g6) (local.get $g7) (local.get $a1)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g8 (call $given (local.get $self) (i32.const 7)))
    (if (i32.eq (local.get $has) (i32.const 8))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_9)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $g6) (local.get $g7) (local.get $g8) (local.get $a1)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g9 (call $given (local.get $self) (i32.const 8)))
    (if (i32.eq (local.get $has) (i32.const 9))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_10)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $g6) (local.get $g7) (local.get $g8) (local.get $g9) (local.get $a1)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g10 (call $given (local.get $self) (i32.const 9)))
    (if (i32.eq (local.get $has) (i32.const 10))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_11)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $g6) (local.get $g7) (local.get $g8) (local.get $g9) (local.get $g10) (local.get $a1)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g11 (call $given (local.get $self) (i32.const 10)))
    (if (i32.eq (local.get $has) (i32.const 11))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_12)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $g6) (local.get $g7) (local.get $g8) (local.get $g9) (local.get $g10) (local.get $g11) (local.get $a1)
          (i32.load offset=8 (local.get $function)))))
    (unreachable))

  (func $waiting_2 (type $code_of_2) (param $self i32) (param $a1 i64) (param $a2 i64) (result i64)
    (local $function i32) (local $has i32) (local $g1 i64) (local $g2 i64) (local $g3 i64) (local $g4 i64) (local $g5 i64) (local $g6 i64) (local $g7 i64) (local $g8 i64) (local $g9 i64) (local $g10 i64)
    (local.set $function (i32.load offset=16 (local.get $self)))
    (local.set $has (i32.load offset=24 (local.get $self)))
    (call $keep (local.get $function))
    (local.set $g1 (call $given (local.get $self) (i32.const 0)))
    (if (i32.eq (local.get $has) (i32.const 1))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_3)
          (local.get $function) (local.get $g1) (local.get $a1) (local.get $a2)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g2 (call $given (local.get $self) (i32.const 1)))
    (if (i32.eq (local.get $has) (i32.const 2))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_4)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $a1) (local.get $a2)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g3 (call $given (local.get $self) (i32.const 2)))
    (if (i32.eq (local.get $has) (i32.const 3))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_5)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $a1) (local.get $a2)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g4 (call $given (local.get $self) (i32.const 3)))
    (if (i32.eq (local.get $has) (i32.const 4))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_6)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $a1) (local.get $a2)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g5 (call $given (local.get $self) (i32.const 4)))
    (if (i32.eq (local.get $has) (i32.const 5))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_7)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $a1) (local.get $a2)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g6 (call $given (local.get $self) (i32.const 5)))
    (if (i32.eq (local.get $has) (i32.const 6))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_8)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $g6) (local.get $a1) (local.get $a2)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g7 (call $given (local.get $self) (i32.const 6)))
    (if (i32.eq (local.get $has) (i32.const 7))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_9)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $g6) (local.get $g7) (local.get $a1) (local.get $a2)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g8 (call $given (local.get $self) (i32.const 7)))
    (if (i32.eq (local.get $has) (i32.const 8))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_10)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $g6) (local.get $g7) (local.get $g8) (local.get $a1) (local.get $a2)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g9 (call $given (local.get $self) (i32.const 8)))
    (if (i32.eq (local.get $has) (i32.const 9))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_11)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $g6) (local.get $g7) (local.get $g8) (local.get $g9) (local.get $a1) (local.get $a2)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g10 (call $given (local.get $self) (i32.const 9)))
    (if (i32.eq (local.get $has) (i32.const 10))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_12)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $g6) (local.get $g7) (local.get $g8) (local.get $g9) (local.get $g10) (local.get $a1) (local.get $a2)
          (i32.load offset=8 (local.get $function)))))
    (unreachable))

  (func $waiting_3 (type $code_of_3) (param $self i32) (param $a1 i64) (param $a2 i64) (param $a3 i64) (result i64)
    (local $function i32) (local $has i32) (local $g1 i64) (local $g2 i64) (local $g3 i64) (local $g4 i64) (local $g5 i64) (local $g6 i64) (local $g7 i64) (local $g8 i64) (local $g9 i64)
    (local.set $function (i32.load offset=16 (local.get $self)))
    (local.set $has (i32.load offset=24 (local.get $self)))
    (call $keep (local.get $function))
    (local.set $g1 (call $given (local.get $self) (i32.const 0)))
    (if (i32.eq (local.get $has) (i32.const 1))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_4)
          (local.get $function) (local.get $g1) (local.get $a1) (local.get $a2) (local.get $a3)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g2 (call $given (local.get $self) (i32.const 1)))
    (if (i32.eq (local.get $has) (i32.const 2))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_5)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $a1) (local.get $a2) (local.get $a3)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g3 (call $given (local.get $self) (i32.const 2)))
    (if (i32.eq (local.get $has) (i32.const 3))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_6)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $a1) (local.get $a2) (local.get $a3)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g4 (call $given (local.get $self) (i32.const 3)))
    (if (i32.eq (local.get $has) (i32.const 4))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_7)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $a1) (local.get $a2) (local.get $a3)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g5 (call $given (local.get $self) (i32.const 4)))
    (if (i32.eq (local.get $has) (i32.const 5))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_8)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $a1) (local.get $a2) (local.get $a3)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g6 (call $given (local.get $self) (i32.const 5)))
    (if (i32.eq (local.get $has) (i32.const 6))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_9)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $g6) (local.get $a1) (local.get $a2) (local.get $a3)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g7 (call $given (local.get $self) (i32.const 6)))
    (if (i32.eq (local.get $has) (i32.const 7))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_10)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $g6) (local.get $g7) (local.get $a1) (local.get $a2) (local.get $a3)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g8 (call $given (local.get $self) (i32.const 7)))
    (if (i32.eq (local.get $has) (i32.const 8))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_11)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $g6) (local.get $g7) (local.get $g8) (local.get $a1) (local.get $a2) (local.get $a3)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g9 (call $given (local.get $self) (i32.const 8)))
    (if (i32.eq (local.get $has) (i32.const 9))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_12)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $g6) (local.get $g7) (local.get $g8) (local.get $g9) (local.get $a1) (local.get $a2) (local.get $a3)
          (i32.load offset=8 (local.get $function)))))
    (unreachable))

  (func $waiting_4 (type $code_of_4) (param $self i32) (param $a1 i64) (param $a2 i64) (param $a3 i64) (param $a4 i64) (result i64)
    (local $function i32) (local $has i32) (local $g1 i64) (local $g2 i64) (local $g3 i64) (local $g4 i64) (local $g5 i64) (local $g6 i64) (local $g7 i64) (local $g8 i64)
    (local.set $function (i32.load offset=16 (local.get $self)))
    (local.set $has (i32.load offset=24 (local.get $self)))
    (call $keep (local.get $function))
    (local.set $g1 (call $given (local.get $self) (i32.const 0)))
    (if (i32.eq (local.get $has) (i32.const 1))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_5)
          (local.get $function) (local.get $g1) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g2 (call $given (local.get $self) (i32.const 1)))
    (if (i32.eq (local.get $has) (i32.const 2))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_6)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g3 (call $given (local.get $self) (i32.const 2)))
    (if (i32.eq (local.get $has) (i32.const 3))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_7)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g4 (call $given (local.get $self) (i32.const 3)))
    (if (i32.eq (local.get $has) (i32.const 4))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_8)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g5 (call $given (local.get $self) (i32.const 4)))
    (if (i32.eq (local.get $has) (i32.const 5))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_9)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g6 (call $given (local.get $self) (i32.const 5)))
    (if (i32.eq (local.get $has) (i32.const 6))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_10)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $g6) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g7 (call $given (local.get $self) (i32.const 6)))
    (if (i32.eq (local.get $has) (i32.const 7))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_11)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $g6) (local.get $g7) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g8 (call $given (local.get $self) (i32.const 7)))
    (if (i32.eq (local.get $has) (i32.const 8))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_12)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $g6) (local.get $g7) (local.get $g8) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4)
          (i32.load offset=8 (local.get $function)))))
    (unreachable))

  (func $waiting_5 (type $code_of_5) (param $self i32) (param $a1 i64) (param $a2 i64) (param $a3 i64) (param $a4 i64) (param $a5 i64) (result i64)
    (local $function i32) (local $has i32) (local $g1 i64) (local $g2 i64) (local $g3 i64) (local $g4 i64) (local $g5 i64) (local $g6 i64) (local $g7 i64)
    (local.set $function (i32.load offset=16 (local.get $self)))
    (local.set $has (i32.load offset=24 (local.get $self)))
    (call $keep (local.get $function))
    (local.set $g1 (call $given (local.get $self) (i32.const 0)))
    (if (i32.eq (local.get $has) (i32.const 1))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_6)
          (local.get $function) (local.get $g1) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g2 (call $given (local.get $self) (i32.const 1)))
    (if (i32.eq (local.get $has) (i32.const 2))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_7)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g3 (call $given (local.get $self) (i32.const 2)))
    (if (i32.eq (local.get $has) (i32.const 3))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_8)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g4 (call $given (local.get $self) (i32.const 3)))
    (if (i32.eq (local.get $has) (i32.const 4))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_9)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g5 (call $given (local.get $self) (i32.const 4)))
    (if (i32.eq (local.get $has) (i32.const 5))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_10)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g6 (call $given (local.get $self) (i32.const 5)))
    (if (i32.eq (local.get $has) (i32.const 6))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_11)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $g6) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g7 (call $given (local.get $self) (i32.const 6)))
    (if (i32.eq (local.get $has) (i32.const 7))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_12)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $g6) (local.get $g7) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5)
          (i32.load offset=8 (local.get $function)))))
    (unreachable))

  (func $waiting_6 (type $code_of_6) (param $self i32) (param $a1 i64) (param $a2 i64) (param $a3 i64) (param $a4 i64) (param $a5 i64) (param $a6 i64) (result i64)
    (local $function i32) (local $has i32) (local $g1 i64) (local $g2 i64) (local $g3 i64) (local $g4 i64) (local $g5 i64) (local $g6 i64)
    (local.set $function (i32.load offset=16 (local.get $self)))
    (local.set $has (i32.load offset=24 (local.get $self)))
    (call $keep (local.get $function))
    (local.set $g1 (call $given (local.get $self) (i32.const 0)))
    (if (i32.eq (local.get $has) (i32.const 1))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_7)
          (local.get $function) (local.get $g1) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g2 (call $given (local.get $self) (i32.const 1)))
    (if (i32.eq (local.get $has) (i32.const 2))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_8)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g3 (call $given (local.get $self) (i32.const 2)))
    (if (i32.eq (local.get $has) (i32.const 3))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_9)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g4 (call $given (local.get $self) (i32.const 3)))
    (if (i32.eq (local.get $has) (i32.const 4))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_10)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g5 (call $given (local.get $self) (i32.const 4)))
    (if (i32.eq (local.get $has) (i32.const 5))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_11)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g6 (call $given (local.get $self) (i32.const 5)))
    (if (i32.eq (local.get $has) (i32.const 6))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_12)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $g6) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6)
          (i32.load offset=8 (local.get $function)))))
    (unreachable))

  (func $waiting_7 (type $code_of_7) (param $self i32) (param $a1 i64) (param $a2 i64) (param $a3 i64) (param $a4 i64) (param $a5 i64) (param $a6 i64) (param $a7 i64) (result i64)
    (local $function i32) (local $has i32) (local $g1 i64) (local $g2 i64) (local $g3 i64) (local $g4 i64) (local $g5 i64)
    (local.set $function (i32.load offset=16 (local.get $self)))
    (local.set $has (i32.load offset=24 (local.get $self)))
    (call $keep (local.get $function))
    (local.set $g1 (call $given (local.get $self) (i32.const 0)))
    (if (i32.eq (local.get $has) (i32.const 1))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_8)
          (local.get $function) (local.get $g1) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g2 (call $given (local.get $self) (i32.const 1)))
    (if (i32.eq (local.get $has) (i32.const 2))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_9)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g3 (call $given (local.get $self) (i32.const 2)))
    (if (i32.eq (local.get $has) (i32.const 3))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_10)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g4 (call $given (local.get $self) (i32.const 3)))
    (if (i32.eq (local.get $has) (i32.const 4))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_11)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g5 (call $given (local.get $self) (i32.const 4)))
    (if (i32.eq (local.get $has) (i32.const 5))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_12)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $g5) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7)
          (i32.load offset=8 (local.get $function)))))
    (unreachable))

  (func $waiting_8 (type $code_of_8) (param $self i32) (param $a1 i64) (param $a2 i64) (param $a3 i64) (param $a4 i64) (param $a5 i64) (param $a6 i64) (param $a7 i64) (param $a8 i64) (result i64)
    (local $function i32) (local $has i32) (local $g1 i64) (local $g2 i64) (local $g3 i64) (local $g4 i64)
    (local.set $function (i32.load offset=16 (local.get $self)))
    (local.set $has (i32.load offset=24 (local.get $self)))
    (call $keep (local.get $function))
    (local.set $g1 (call $given (local.get $self) (i32.const 0)))
    (if (i32.eq (local.get $has) (i32.const 1))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_9)
          (local.get $function) (local.get $g1) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g2 (call $given (local.get $self) (i32.const 1)))
    (if (i32.eq (local.get $has) (i32.const 2))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_10)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g3 (call $given (local.get $self) (i32.const 2)))
    (if (i32.eq (local.get $has) (i32.const 3))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_11)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g4 (call $given (local.get $self) (i32.const 3)))
    (if (i32.eq (local.get $has) (i32.const 4))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_12)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $g4) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8)
          (i32.load offset=8 (local.get $function)))))
    (unreachable))

  (func $waiting_9 (type $code_of_9) (param $self i32) (param $a1 i64) (param $a2 i64) (param $a3 i64) (param $a4 i64) (param $a5 i64) (param $a6 i64) (param $a7 i64) (param $a8 i64) (param $a9 i64) (result i64)
    (local $function i32) (local $has i32) (local $g1 i64) (local $g2 i64) (local $g3 i64)
    (local.set $function (i32.load offset=16 (local.get $self)))
    (local.set $has (i32.load offset=24 (local.get $self)))
    (call $keep (local.get $function))
    (local.set $g1 (call $given (local.get $self) (i32.const 0)))
    (if (i32.eq (local.get $has) (i32.const 1))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_10)
          (local.get $function) (local.get $g1) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g2 (call $given (local.get $self) (i32.const 1)))
    (if (i32.eq (local.get $has) (i32.const 2))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_11)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g3 (call $given (local.get $self) (i32.const 2)))
    (if (i32.eq (local.get $has) (i32.const 3))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_12)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $g3) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9)
          (i32.load offset=8 (local.get $function)))))
    (unreachable))

  (func $waiting_10 (type $code_of_10) (param $self i32) (param $a1 i64) (param $a2 i64) (param $a3 i64) (param $a4 i64) (param $a5 i64) (param $a6 i64) (param $a7 i64) (param $a8 i64) (param $a9 i64) (param $a10 i64) (result i64)
    (local $function i32) (local $has i32) (local $g1 i64) (local $g2 i64)
    (local.set $function (i32.load offset=16 (local.get $self)))
    (local.set $has (i32.load offset=24 (local.get $self)))
    (call $keep (local.get $function))
    (local.set $g1 (call $given (local.get $self) (i32.const 0)))
    (if (i32.eq (local.get $has) (i32.const 1))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_11)
          (local.get $function) (local.get $g1) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10)
          (i32.load offset=8 (local.get $function)))))
    (local.set $g2 (call $given (local.get $self) (i32.const 1)))
    (if (i32.eq (local.get $has) (i32.const 2))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_12)
          (local.get $function) (local.get $g1) (local.get $g2) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10)
          (i32.load offset=8 (local.get $function)))))
    (unreachable))

  (func $waiting_11 (type $code_of_11) (param $self i32) (param $a1 i64) (param $a2 i64) (param $a3 i64) (param $a4 i64) (param $a5 i64) (param $a6 i64) (param $a7 i64) (param $a8 i64) (param $a9 i64) (param $a10 i64) (param $a11 i64) (result i64)
    (local $function i32) (local $has i32) (local $g1 i64)
    (local.set $function (i32.load offset=16 (local.get $self)))
    (local.set $has (i32.load offset=24 (local.get $self)))
    (call $keep (local.get $function))
    (local.set $g1 (call $given (local.get $self) (i32.const 0)))
    (if (i32.eq (local.get $has) (i32.const 1))
      (then
        (call $release (local.get $self))
        (return_call_indirect $functions (type $code_of_12)
          (local.get $function) (local.get $g1) (local.get $a1) (local.get $a2) (local.get $a3) (local.get $a4) (local.get $a5) (local.get $a6) (local.get $a7) (local.get $a8) (local.get $a9) (local.get $a10) (local.get $a11)
          (i32.load offset=8 (local.get $function)))))
    (unreachable))

  ;; ---- Copies of `ref` cells, to show them
  ;;
  ;; A cell can be in its own content. So whoever copies a value notes each cell before its content, until the next value
  ;; is copied.

  (type $shown (struct (field $cell i32) (field $copy (ref $ref)) (field $before (ref null $shown))))
  (global $shown_cells (mut (ref null $shown)) (ref.null $shown))

  (func (export "forget_cells") (global.set $shown_cells (ref.null $shown)))

  ;; The copy of $cell. The first time it is a new one, and the second result is 1: then the caller copies the content.
  (func (export "shown_cell") (param $cell i32) (result (ref $ref) i32)
    (local $entry (ref null $shown)) (local $copy (ref $ref))
    (local.set $entry (global.get $shown_cells))
    (block $new
      (loop $next
        (br_if $new (ref.is_null (local.get $entry)))
        (if (i32.eq (struct.get $shown $cell (local.get $entry)) (local.get $cell))
          (then (return (struct.get $shown $copy (local.get $entry)) (i32.const 0))))
        (local.set $entry (struct.get $shown $before (local.get $entry)))
        (br $next)))
    (local.set $copy (struct.new $ref (ref.null eq) (i32.const 0)))
    (global.set $shown_cells (struct.new $shown (local.get $cell) (local.get $copy) (global.get $shown_cells)))
    (local.get $copy) (i32.const 1))

  ;; Computes the value of a `lazy` unless that was done before. $lazy is lent. Its slots are: while it is computed, the
  ;; number of the era; the function value that computes it, or 0 when it is done; and the value.
  ;; If that ends with an exception, the next call tries again. A body that needs the value it computes is a failed check.
  (func (export "force") (param $lazy i32)
    (local $body i32) (local $exception exnref)
    (local.set $body (i32.load offset=16 (local.get $lazy)))
    (if (i32.eqz (local.get $body)) (then (return)))
    ;; A debugger that looks leaves it as it is: the program computes it itself, and may be doing so now. Only the value
    ;; is written, for the caller, and the program will write it again. The one before it is lost, and never freed.
    (if (global.get $looking)
      (then
        (call $keep (local.get $body))
        (i64.store offset=24 (local.get $lazy)
          (call_indirect $functions (type $code_of_lazy)
            (local.get $body)
            (i32.load offset=8 (local.get $body))))
        (return)))
    (if (i32.eq (i32.load offset=8 (local.get $lazy)) (global.get $era))
      ;; RuntimeCheck LazyNeedsItself
      (then (throw $failure (i32.const -1) (i32.const 0))))
    (i32.store offset=8 (local.get $lazy) (global.get $era))
    (local.set $exception
      (block $failed (result exnref)
        (try_table (catch_all_ref $failed)
          ;; The call takes over one user of the function value.
          (call $keep (local.get $body))
          (i64.store offset=24 (local.get $lazy)
            (call_indirect $functions (type $code_of_lazy)
              (local.get $body)
              (i32.load offset=8 (local.get $body)))))
        (i32.store offset=16 (local.get $lazy) (i32.const 0))
        (call $release (local.get $body))
        (return)))
    (i32.store offset=8 (local.get $lazy) (i32.const 0))
    (throw_ref (local.get $exception)))
  (type $code_of_lazy (func (param i32) (result i64)))

  ;; The program keeps $value until its end, so nobody could have forgotten to release it.
  (func (export "forever") (param $value i32) (result i32)
    (global.set $objects (i32.sub (global.get $objects) (i32.const 1)))
    (local.get $value))

  ;; The host keeps $value until the program ends, and takes over one user. One that somebody else keeps as well is
  ;; counted there, or lives as long as the program already.
  (func (export "handed_over") (param $value i32)
    (if (i32.eq (i32.load (local.get $value)) (i32.const 1))
      (then (global.set $objects (i32.sub (global.get $objects) (i32.const 1))))))

  ;; Whether the texts $left and $right have the same bytes: 1 or 0.
  (func (export "equal_texts") (param $left i32) (param $right i32) (result i32)
    (if (i64.ne (i64.load offset=8 (local.get $left)) (i64.load offset=8 (local.get $right)))
      (then (return (i32.const 0))))
    (i32.eqz (call $compare_texts (local.get $left) (local.get $right))))

  ;; A text with room for $size bytes, which hold anything, and for 8 more, which `append` can write to.
  (func $new_text (export "new_text") (param $size i64) (result i32)
    (local $slots i64) (local $text i32)
    (if (i64.le_u (local.get $size) (i64.const 0x7fffff00))
      (then
        ;; Small ones come from the heap of the thread, which needs no lock.
        (local.set $slots (i64.shr_u (i64.add (local.get $size) (i64.const 23)) (i64.const 3)))
        (local.set $text
          (if (result i32) (i64.lt_u (local.get $slots) (i64.const 254))
            (then (call $make (i32.wrap_i64 (local.get $slots))))
            (else (call $make_bytes (i32.add (i32.wrap_i64 (local.get $size)) (i32.const 16))))))))
    (if (i32.eqz (local.get $text)) (then (unreachable)))
    (i64.store offset=8 (local.get $text) (local.get $size))
    (local.get $text))

  ;; Copies the bytes of $text to $to, 8 at a time, and up to 7 more. The result is the address behind them.
  (func (export "append") (param $to i32) (param $text i32) (result i32)
    (local $end i32)
    (local.set $end (i32.add (local.get $to) (i32.load offset=8 (local.get $text))))
    (block $done
      (loop $next
        (br_if $done (i32.ge_u (local.get $to) (local.get $end)))
        (i64.store align=1 (local.get $to) (i64.load offset=16 align=1 (local.get $text)))
        (local.set $to (i32.add (local.get $to) (i32.const 8)))
        (local.set $text (i32.add (local.get $text) (i32.const 8)))
        (br $next)))
    (local.get $end))

  ;; An integer in decimal digits. $value has its sign in all higher bits if $signed is 1.
  (func (export "text_of_integer") (param $value i64) (param $signed i32) (result i32)
    (local $rest i64) (local $size i64) (local $text i32) (local $at i32) (local $negative i32)
    (if (local.get $signed)
      (then
        (local.set $negative (i64.lt_s (local.get $value) (i64.const 0)))
        ;; As an unsigned number, this is right for the smallest one, too.
        (if (local.get $negative) (then (local.set $value (i64.sub (i64.const 0) (local.get $value)))))))
    (local.set $size (i64.extend_i32_u (local.get $negative)))
    (local.set $rest (local.get $value))
    (loop $next
      (local.set $size (i64.add (local.get $size) (i64.const 1)))
      (local.set $rest (i64.div_u (local.get $rest) (i64.const 10)))
      (br_if $next (i64.ne (local.get $rest) (i64.const 0))))
    (local.set $text (call $new_text (local.get $size)))
    (local.set $at (i32.add (local.get $text) (i32.wrap_i64 (local.get $size))))
    (loop $next
      (local.set $rest (i64.div_u (local.get $value) (i64.const 10)))
      (i32.store8 offset=15 (local.get $at)
        (i32.add
          (i32.const 48)
          (i32.wrap_i64 (i64.sub (local.get $value) (i64.mul (local.get $rest) (i64.const 10))))))
      (local.set $at (i32.sub (local.get $at) (i32.const 1)))
      (local.set $value (local.get $rest))
      (br_if $next (i64.ne (local.get $value) (i64.const 0))))
    (if (local.get $negative) (then (i32.store8 offset=16 (local.get $text) (i32.const 45))))
    (local.get $text))

  ;; A counted text with the bytes of a collected one.
  (func (export "from_string") (param $string (ref $string)) (result i32)
    (local $text i32) (local $index i32) (local $size i32)
    (local.set $size (array.len (local.get $string)))
    (local.set $text (call $new_text (i64.extend_i32_u (local.get $size))))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (local.get $size)))
        (i32.store8 offset=16 (i32.add (local.get $text) (local.get $index))
          (array.get_u $string (local.get $string) (local.get $index)))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    (local.get $text))

  ;; A collected text with the bytes of a counted one, which it takes over.
  (func (export "to_string") (param $text i32) (result (ref $string))
    (local $string (ref $string)) (local $index i32) (local $size i32)
    (local.set $size (i32.load offset=8 (local.get $text)))
    (local.set $string (array.new_default $string (local.get $size)))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (local.get $size)))
        (array.set $string (local.get $string) (local.get $index)
          (i32.load8_u offset=16 (i32.add (local.get $text) (local.get $index))))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    (call $release (local.get $text))
    (local.get $string))

  ;; The number of the case of a value of kind 7.
  (func $case_of (param $value i32) (result i32)
    (if (result i32) (i32.lt_u (local.get $value) (i32.const 256))
      (then (local.get $value))
      (else (i32.shr_u (i32.load offset=4 (local.get $value)) (i32.const 24)))))

  ;; Whether two values of a type are equal: 1 or 0. Both are lent. The program ends if there is no memory left.
  ;;
  ;; It does not call itself, since a value can be deep and the stack is not. What is still to be compared stands in
  ;; objects: a description, a value of each side, and the next such object, which alone counts as a value.
  (func $equal (export "equal") (param $type i32) (param $left i64) (param $right i64) (result i32)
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
          ;; Two bigints are equal if their bytes are.
          (if (i32.or (i32.eq (local.get $kind) (i32.const 5)) (i32.eq (local.get $kind) (i32.const 9)))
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

  ;; ---- Values that occur more than once

  ;; A number for a value, the same for all that are equal to it. $value is lent, and of a type that can be compared. As
  ;; `equal`, it does not call itself: what is left to do stands in objects.
  (func $hash (export "hash") (param $type i32) (param $value i64) (result i32)
    (local $hash i64) (local $kind i32) (local $later i32) (local $new i32) (local $object i32) (local $index i32)
    (local $fields i32) (local $number f64)
    (local.set $hash (i64.const 0x9e3779b97f4a7c15))
    (loop $next
      (block $done
        (local.set $kind (i32.load (local.get $type)))
        (br_if $done (i32.eqz (local.get $kind)))
        (local.set $object (i32.wrap_i64 (local.get $value)))
        (if (i32.eq (i32.shr_u (i32.add (local.get $kind) (i32.const 1)) (i32.const 1)) (i32.const 2))
          (then
            (local.set $number
              (if (result f64) (i32.eq (local.get $kind) (i32.const 3))
                (then (f64.promote_f32 (f32.reinterpret_i32 (local.get $object))))
                (else (f64.reinterpret_i64 (local.get $value)))))
            ;; 0.0 and -0.0 are equal. Not-a-number equals nothing, so each one gets a number of its own: with the same one,
            ;; many of them would be compared with each other.
            (local.set $value (i64.reinterpret_f64 (f64.add (local.get $number) (f64.const 0))))
            (if (f64.ne (local.get $number) (local.get $number))
              (then
                (global.set $nans (i64.add (global.get $nans) (i64.const 1)))
                (local.set $value (global.get $nans))))))
        (if (i32.ge_u (local.get $kind) (i32.const 5))
          (then
            (if (i32.or (i32.eq (local.get $kind) (i32.const 5)) (i32.eq (local.get $kind) (i32.const 9)))
              (then
                (local.set $index (i32.load offset=8 (local.get $object)))
                (local.set $value (i64.extend_i32_u (local.get $index)))
                (block $end
                  (loop $bytes
                    (br_if $end (i32.lt_u (local.get $index) (i32.const 8)))
                    (local.set $hash
                      (i64.mul
                        (i64.xor (i64.rotl (local.get $hash) (i64.const 27)) (i64.load offset=16 align=1 (local.get $object)))
                        (i64.const 0x9fb21c651e98df25)))
                    (local.set $object (i32.add (local.get $object) (i32.const 8)))
                    (local.set $index (i32.sub (local.get $index) (i32.const 8)))
                    (br $bytes)))
                (block $end
                  (loop $bytes
                    (br_if $end (i32.eqz (local.get $index)))
                    (local.set $value
                      (i64.xor (i64.rotl (local.get $value) (i64.const 8)) (i64.load8_u offset=16 (local.get $object))))
                    (local.set $object (i32.add (local.get $object) (i32.const 1)))
                    (local.set $index (i32.sub (local.get $index) (i32.const 1)))
                    (br $bytes))))
              (else
                (call $count)
                (if (i32.eq (local.get $kind) (i32.const 6))
                  (then
                    (local.set $value (i64.extend_i32_u (i32.ne (local.get $object) (i32.const 0))))
                    (if (local.get $object)
                      (then
                        (local.set $later
                          (call $hash_later
                            (local.get $type) (i64.load32_u offset=16 (local.get $object)) (local.get $later)))
                        (local.set $later
                          (call $hash_later
                            (i32.load offset=4 (local.get $type)) (i64.load offset=8 (local.get $object))
                            (local.get $later))))))
                  (else
                    (local.set $index (call $case_of (local.get $object)))
                    (local.set $value (i64.extend_i32_u (local.get $index)))
                    (if (i32.ge_u (local.get $object) (i32.const 256))
                      (then
                        (local.set $fields
                          (i32.load offset=8 (i32.add (local.get $type) (i32.shl (local.get $index) (i32.const 2)))))
                        (local.set $index (i32.load (local.get $fields)))
                        (block $end
                          (loop $field
                            (br_if $end (i32.eqz (local.get $index)))
                            (local.set $index (i32.sub (local.get $index) (i32.const 1)))
                            (local.set $later
                              (call $hash_later
                                (i32.load offset=4
                                  (i32.add (local.get $fields) (i32.shl (local.get $index) (i32.const 2))))
                                (i64.load offset=8
                                  (i32.add (local.get $object) (i32.shl (local.get $index) (i32.const 3))))
                                (local.get $later)))
                            (br $field)))))))))))
        (local.set $hash
          (i64.mul
            (i64.xor (i64.rotl (local.get $hash) (i64.const 27)) (local.get $value))
            (i64.const 0x9fb21c651e98df25))))
      (if (local.get $later)
        (then
          ;; Its next one is taken out before it is released.
          (local.set $new (local.get $later))
          (local.set $type (i32.load offset=8 (local.get $new)))
          (local.set $value (i64.load offset=16 (local.get $new)))
          (local.set $later (i32.load offset=24 (local.get $new)))
          (i32.store offset=24 (local.get $new) (i32.const 0))
          (call $release (local.get $new))
          (br $next))))
    ;; The higher bits depend on all of the value.
    (i32.wrap_i64
      (i64.shr_u
        (i64.mul (i64.xor (local.get $hash) (i64.shr_u (local.get $hash) (i64.const 32))) (i64.const 0x9e3779b97f4a7c15))
        (i64.const 32))))

  ;; Notes a value for `hash`, in front of $later. Only $later counts as a value.
  (func $hash_later (param $type i32) (param $value i64) (param $later i32) (result i32)
    (local $new i32)
    (local.set $new (call $make (i32.const 0x403)))
    (if (i32.eqz (local.get $new)) (then (unreachable)))
    (i32.store offset=8 (local.get $new) (local.get $type))
    (i64.store offset=16 (local.get $new) (local.get $value))
    (i32.store offset=24 (local.get $new) (local.get $later))
    (local.get $new))

  ;; How many not-a-numbers `hash` has seen.
  (global $nans (mut i64) (i64.const 0))

  ;; A table for as many objects as $list has elements: an object for bytes. Slot 0 is the number
  ;; of its places, a power of two, less one.
  ;; A place has the hash and the address of an object whose slot 0 is the value, or 0.
  (func $new_table (param $list i32) (result i32)
    (local $length i32) (local $places i32) (local $table i32)
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $list)))
        (local.set $length (i32.add (local.get $length) (i32.const 1)))
        (local.set $list (i32.load offset=16 (local.get $list)))
        (br $next)))
    ;; At most two thirds of them are used.
    (local.set $places (i32.const 4))
    (block $end
      (loop $next
        (br_if $end
          (i32.ge_u (local.get $places) (i32.add (local.get $length) (i32.shr_u (local.get $length) (i32.const 1)))))
        (local.set $places (i32.shl (local.get $places) (i32.const 1)))
        (br $next)))
    (if (i32.gt_u (local.get $places) (i32.const 0x7ffffff)) (then (unreachable)))
    (local.set $table (call $make_bytes (i32.add (i32.shl (local.get $places) (i32.const 3)) (i32.const 8))))
    (if (i32.eqz (local.get $table)) (then (unreachable)))
    (i32.store offset=8 (local.get $table) (i32.sub (local.get $places) (i32.const 1)))
    (memory.fill (i32.add (local.get $table) (i32.const 16)) (i32.const 0) (i32.shl (local.get $places) (i32.const 3)))
    (local.get $table))

  ;; The place in $table of what is equal to $value, or the free one where it belongs.
  (func $place_of (param $table i32) (param $type i32) (param $value i64) (param $hash i32) (result i32)
    (local $index i32) (local $place i32) (local $object i32)
    (local.set $index (local.get $hash))
    (loop $next
      (local.set $index (i32.and (local.get $index) (i32.load offset=8 (local.get $table))))
      (local.set $place (i32.add (i32.add (local.get $table) (i32.const 16)) (i32.shl (local.get $index) (i32.const 3))))
      (local.set $object (i32.load offset=4 (local.get $place)))
      (if (i32.eqz (local.get $object)) (then (return (local.get $place))))
      (if (i32.eq (i32.load (local.get $place)) (local.get $hash))
        (then
          (if (call $equal (local.get $type) (i64.load offset=8 (local.get $object)) (local.get $value))
            (then (return (local.get $place))))))
      (local.set $index (i32.add (local.get $index) (i32.const 1)))
      (br $next))
    (unreachable))

  ;; `distinct` of Prelude.endo, which says what it does. $type describes the elements. It takes $list over.
  (func (export "distinct") (param $list i32) (param $type i32) (result i32)
    (local $table i32) (local $rest i32) (local $hash i32) (local $place i32) (local $cell i32) (local $first i32)
    (local $last i32) (local $info i32)
    (local.set $table (call $new_table (local.get $list)))
    (local.set $rest (local.get $list))
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $rest)))
        (call $count)
        (local.set $hash (call $hash (local.get $type) (i64.load offset=8 (local.get $rest))))
        (local.set $place
          (call $place_of (local.get $table) (local.get $type) (i64.load offset=8 (local.get $rest)) (local.get $hash)))
        (if (i32.eqz (i32.load offset=4 (local.get $place)))
          (then
            (local.set $info (i32.load offset=4 (local.get $rest)))
            (local.set $cell (call $make (local.get $info)))
            (if (i32.eqz (local.get $cell)) (then (unreachable)))
            (i64.store offset=8 (local.get $cell) (i64.load offset=8 (local.get $rest)))
            (i64.store offset=16 (local.get $cell) (i64.const 0))
            (if (i32.and (local.get $info) (i32.const 0x100))
              (then (call $keep (i32.load offset=8 (local.get $rest)))))
            (i32.store (local.get $place) (local.get $hash))
            (i32.store offset=4 (local.get $place) (local.get $cell))
            (if (local.get $last)
              (then (i32.store offset=16 (local.get $last) (local.get $cell)))
              (else (local.set $first (local.get $cell))))
            (local.set $last (local.get $cell))))
        (local.set $rest (i32.load offset=16 (local.get $rest)))
        (br $next)))
    (call $release (local.get $table))
    (call $release (local.get $list))
    (local.get $first))

  ;; `grouped` of Prelude.endo, which says what it does. $type describes the keys. It takes $pairs over.
  ;;
  ;; Meanwhile, a group has the last cell of its list, and that has the first one behind it.
  (func (export "grouped") (param $pairs i32) (param $type i32) (result i32)
    (local $table i32) (local $rest i32) (local $hash i32) (local $place i32) (local $cell i32) (local $first i32)
    (local $last i32) (local $info i32) (local $pair i32) (local $group i32) (local $before i32)
    (local.set $table (call $new_table (local.get $pairs)))
    (local.set $rest (local.get $pairs))
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $rest)))
        (call $count)
        (local.set $pair (i32.load offset=8 (local.get $rest)))
        (local.set $info (i32.load offset=4 (local.get $pair)))
        ;; A cell for the value, whose users the second bit tells.
        (local.set $cell
          (call $make (i32.or (i32.const 0x202) (i32.and (i32.shr_u (local.get $info) (i32.const 1)) (i32.const 0x100)))))
        (if (i32.eqz (local.get $cell)) (then (unreachable)))
        (i64.store offset=8 (local.get $cell) (i64.load offset=16 (local.get $pair)))
        (i64.store offset=16 (local.get $cell) (i64.extend_i32_u (local.get $cell)))
        (if (i32.and (local.get $info) (i32.const 0x200))
          (then (call $keep (i32.load offset=16 (local.get $pair)))))
        (local.set $hash (call $hash (local.get $type) (i64.load offset=8 (local.get $pair))))
        (local.set $place
          (call $place_of (local.get $table) (local.get $type) (i64.load offset=8 (local.get $pair)) (local.get $hash)))
        (local.set $group (i32.load offset=4 (local.get $place)))
        (if (local.get $group)
          (then
            (local.set $before (i32.load offset=16 (local.get $group)))
            (i32.store offset=16 (local.get $cell) (i32.load offset=16 (local.get $before)))
            (i32.store offset=16 (local.get $before) (local.get $cell))
            (i32.store offset=16 (local.get $group) (local.get $cell)))
          (else
            (local.set $group (call $make (i32.or (i32.const 0x202) (i32.and (local.get $info) (i32.const 0x100)))))
            (if (i32.eqz (local.get $group)) (then (unreachable)))
            (i64.store offset=8 (local.get $group) (i64.load offset=8 (local.get $pair)))
            (i64.store offset=16 (local.get $group) (i64.extend_i32_u (local.get $cell)))
            (if (i32.and (local.get $info) (i32.const 0x100))
              (then (call $keep (i32.load offset=8 (local.get $pair)))))
            (i32.store (local.get $place) (local.get $hash))
            (i32.store offset=4 (local.get $place) (local.get $group))
            (local.set $cell (call $make (i32.const 0x302)))
            (if (i32.eqz (local.get $cell)) (then (unreachable)))
            (i64.store offset=8 (local.get $cell) (i64.extend_i32_u (local.get $group)))
            (i64.store offset=16 (local.get $cell) (i64.const 0))
            (if (local.get $last)
              (then (i32.store offset=16 (local.get $last) (local.get $cell)))
              (else (local.set $first (local.get $cell))))
            (local.set $last (local.get $cell))))
        (local.set $rest (i32.load offset=16 (local.get $rest)))
        (br $next)))
    (local.set $rest (local.get $first))
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $rest)))
        (local.set $group (i32.load offset=8 (local.get $rest)))
        (local.set $before (i32.load offset=16 (local.get $group)))
        (i32.store offset=16 (local.get $group) (i32.load offset=16 (local.get $before)))
        (i32.store offset=16 (local.get $before) (i32.const 0))
        (local.set $rest (i32.load offset=16 (local.get $rest)))
        (br $next)))
    (call $release (local.get $table))
    (call $release (local.get $pairs))
    (local.get $first))

  ;; How two values of a type with an order compare: 1 less, 2 equal, 4 greater, 0 none of them, as with nan. Both are
  ;; lent. The type is of the kinds 1 to 5, or one of the records Size, TimeSpan and DateTime.
  (func (export "order") (param $type i32) (param $left i64) (param $right i64) (result i32)
    (local $kind i32) (local $a f64) (local $b f64)
    (local.set $kind (i32.load (local.get $type)))
    ;; The only objects with an order are a Size, a TimeSpan and a DateTime. They go by their last field, an `i64`.
    (if (i32.eq (local.get $kind) (i32.const 7))
      (then
        (local.set $kind (i32.const 1))
        (local.set $left (call $last_slot (i32.wrap_i64 (local.get $left))))
        (local.set $right (call $last_slot (i32.wrap_i64 (local.get $right))))))
    (if (i32.eq (local.get $kind) (i32.const 9))
      (then
        (local.set $kind (i32.const 1))
        (local.set $left
          (i64.extend_i32_s (call $compare_bigints (i32.wrap_i64 (local.get $left)) (i32.wrap_i64 (local.get $right)))))
        (local.set $right (i64.const 0))))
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

  ;; How two bigints compare: below 0, 0 or above 0.
  (func $compare_bigints (param $left i32) (param $right i32) (result i32)
    (local $sign i32) (local $at i32) (local $a i32) (local $b i32)
    (local.set $a (i32.load offset=16 (local.get $left)))
    (local.set $b (i32.load offset=16 (local.get $right)))
    (if (i32.ne (local.get $a) (local.get $b)) (then (return (i32.sub (local.get $b) (local.get $a)))))
    (local.set $sign (select (i32.const -1) (i32.const 1) (local.get $a)))
    (local.set $at (i32.load offset=8 (local.get $left)))
    (local.set $b (i32.load offset=8 (local.get $right)))
    (if (i32.ne (local.get $at) (local.get $b))
      (then (return (select (local.get $sign) (i32.sub (i32.const 0) (local.get $sign)) (i32.gt_u (local.get $at) (local.get $b))))))
    ;; From the highest digit down to the first one, which is behind the sign.
    (block $end
      (loop $next
        (local.set $at (i32.sub (local.get $at) (i32.const 4)))
        (br_if $end (i32.eqz (local.get $at)))
        (local.set $a (i32.load offset=16 (i32.add (local.get $left) (local.get $at))))
        (local.set $b (i32.load offset=16 (i32.add (local.get $right) (local.get $at))))
        (br_if $next (i32.eq (local.get $a) (local.get $b)))
        (return
          (select (local.get $sign) (i32.sub (i32.const 0) (local.get $sign)) (i32.gt_u (local.get $a) (local.get $b))))))
    (i32.const 0))

  ;; A counted copy of a collected bigint.
  (func (export "from_bigint") (param $bigint (ref $bigint)) (result i32)
    (local $copy i32) (local $index i32) (local $count i32) (local $digits (ref $magnitude))
    (local.set $digits (struct.get $bigint $digits (local.get $bigint)))
    (local.set $count (array.len (local.get $digits)))
    (local.set $copy (call $new_text (i64.shl (i64.extend_i32_u (i32.add (local.get $count) (i32.const 1))) (i64.const 2))))
    (i32.store offset=16 (local.get $copy) (struct.get $bigint $negative (local.get $bigint)))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (local.get $count)))
        (i32.store offset=20 (i32.add (local.get $copy) (i32.shl (local.get $index) (i32.const 2)))
          (array.get $magnitude (local.get $digits) (local.get $index)))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    (local.get $copy))

  ;; A collected copy of a counted bigint, which it takes over.
  (func (export "to_bigint") (param $value i32) (result (ref $bigint))
    (local $digits (ref $magnitude)) (local $index i32) (local $count i32) (local $negative i32)
    (local.set $negative (i32.load offset=16 (local.get $value)))
    (local.set $count (i32.sub (i32.shr_u (i32.load offset=8 (local.get $value)) (i32.const 2)) (i32.const 1)))
    (local.set $digits (array.new_default $magnitude (local.get $count)))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (local.get $count)))
        (array.set $magnitude (local.get $digits) (local.get $index)
          (i32.load offset=20 (i32.add (local.get $value) (i32.shl (local.get $index) (i32.const 2)))))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    (call $release (local.get $value))
    (struct.new $bigint (local.get $negative) (local.get $digits)))

  ;; The last slot of $object.
  (func $last_slot (param $object i32) (result i64)
    (i64.load
      (i32.add
        (local.get $object)
        (i32.shl (i32.and (i32.load offset=4 (local.get $object)) (i32.const 0xff)) (i32.const 3)))))
)
