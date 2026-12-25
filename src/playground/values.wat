;; SPDX-License-Identifier: Apache-2.0
;;
;; Opens values of programs for JavaScript, which cannot look into arrays and structs: copies arrays from and to a memory,
;; which it can read, and gives the fields of structs.
(module
  ;; The same types as in runtime.wat. Types are the same in all modules if their groups are, so these have to be copies,
  ;; with the fields and the order from there.
  (type $string (array (mut i8)))
  (type $magnitude (array (mut i32)))
  (type $cell (struct
    (field $head eqref)
    (field $tail (mut (ref null $cell)))))
  (type $strings (array (mut (ref $string))))
  (type $values (array eqref))
  (rec
    (type $descriptor (struct
      (field $kind i32)
      (field $type_name (ref $string))
      (field $case_name (ref $string))
      (field $case_number i32)
      (field $field_names (ref $strings))
      (field $unpack (ref $unpack))))
    (type $object (sub (struct (field $descriptor (ref $descriptor)))))
    (type $unpack (func (param (ref $object)) (result (ref $values)))))
  (type $object_value (sub final $object (struct (field (ref $descriptor)) (field eqref))))
  (type $object_number (sub final $object (struct (field (ref $descriptor)) (field i64))))
  (type $object_3_values (sub final $object (struct
    (field (ref $descriptor)) (field eqref) (field eqref) (field eqref))))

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

  (func (export "length") (param $array (ref array)) (result i32)
    (array.len (local.get $array)))

  ;; Copies a text to the memory at $to.
  (func (export "read_text") (param $text (ref array)) (param $to i32)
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
  (func (export "make_text") (param $from i32) (param $size i32) (result (ref array))
    (local $bytes (ref $string)) (local $index i32)
    (local.set $bytes (array.new_default $string (local.get $size)))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (local.get $size)))
        (array.set $string (local.get $bytes) (local.get $index)
          (i32.load8_u (i32.add (local.get $from) (local.get $index))))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    (local.get $bytes))

  ;; Writes $size bytes of the memory at $from into the start of a text that is at least as long.
  (func (export "fill_text") (param $text (ref array)) (param $from i32) (param $size i32)
    (local $bytes (ref $string)) (local $index i32)
    (local.set $bytes (ref.cast (ref $string) (local.get $text)))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (local.get $size)))
        (array.set $string (local.get $bytes) (local.get $index)
          (i32.load8_u (i32.add (local.get $from) (local.get $index))))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next))))

  ;; Copies the digits of a bigint to the memory at $to.
  (func (export "read_digits") (param $number (ref array)) (param $to i32)
    (local $digits (ref $magnitude)) (local $index i32)
    (local.set $digits (ref.cast (ref $magnitude) (local.get $number)))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (array.len (local.get $digits))))
        (i32.store
          (i32.add (local.get $to) (i32.shl (local.get $index) (i32.const 2)))
          (array.get $magnitude (local.get $digits) (local.get $index)))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next))))

  ;; Makes the digits of a bigint of $count digits of the memory at $from.
  (func (export "make_digits") (param $from i32) (param $count i32) (result (ref array))
    (local $digits (ref $magnitude)) (local $index i32)
    (local.set $digits (array.new_default $magnitude (local.get $count)))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (local.get $count)))
        (array.set $magnitude (local.get $digits) (local.get $index)
          (i32.load (i32.add (local.get $from) (i32.shl (local.get $index) (i32.const 2)))))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    (local.get $digits))

  ;; Whether the only field of an object is an i64, which `number` gives; `value` gives the fields of all others.
  (func (export "is_number") (param $value eqref) (result i32)
    (ref.test (ref $object_number) (local.get $value)))
  (func (export "number") (param $value eqref) (result i64)
    (struct.get $object_number 1 (ref.cast (ref $object_number) (local.get $value))))

  ;; A field of a cell, or of an object, where field 0 is the descriptor. Traps for every other value.
  (func (export "value") (param $value eqref) (param $index i32) (result eqref)
    (local $three (ref $object_3_values))
    (if (ref.test (ref $cell) (local.get $value))
      (then
        (return
          (if (result eqref) (local.get $index)
            (then (struct.get $cell $tail (ref.cast (ref $cell) (local.get $value))))
            (else (struct.get $cell $head (ref.cast (ref $cell) (local.get $value))))))))
    (if (ref.test (ref $object_value) (local.get $value))
      (then (return (struct.get $object_value 1 (ref.cast (ref $object_value) (local.get $value))))))
    (local.set $three (ref.cast (ref $object_3_values) (local.get $value)))
    (if (i32.eq (local.get $index) (i32.const 1))
      (then (return (struct.get $object_3_values 1 (local.get $three)))))
    (if (i32.eq (local.get $index) (i32.const 2))
      (then (return (struct.get $object_3_values 2 (local.get $three)))))
    (struct.get $object_3_values 3 (local.get $three)))

  ;; Stops the program. An exception of JavaScript would not do: a program catches it and runs its cleanup.
  (func (export "stop")
    (unreachable)))
