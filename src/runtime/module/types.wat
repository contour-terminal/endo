  ;; The types that all modules of the runtime share. The tool endo-assemble-wat puts this text into each of them at
  ;; `;; include: types.wat`. Types are the same in all modules if they are written in the same way.

  ;; What `enter` runs: a program takes nothing and returns nothing.
  (type $program (func))

  ;; Text in UTF-8. In a group of its own, so that the host can make the same type.
  (type $string (array (mut i8)))

  ;; The boxes. Types of one shape are different only within one group, so they are all in this one.
  (rec
    ;; A box of a signed integer of at most 32 bits.
    (type $box_signed (sub (struct (field i32))))
    (type $box_i8 (sub final $box_signed (struct (field i32))))
    (type $box_i16 (sub final $box_signed (struct (field i32))))
    (type $box_i32 (sub final $box_signed (struct (field i32))))
    ;; A box of an unsigned integer of at most 32 bits.
    (type $box_unsigned (sub (struct (field i32))))
    (type $box_u8 (sub final $box_unsigned (struct (field i32))))
    (type $box_u16 (sub final $box_unsigned (struct (field i32))))
    (type $box_u32 (sub final $box_unsigned (struct (field i32))))
    (type $box_i64 (struct (field i64)))
    (type $box_u64 (struct (field i64)))
    (type $box_f32 (struct (field f32)))
    (type $box_f64 (struct (field f64)))
    ;; 0 or 1
    (type $box_bool (struct (field i32)))
    ;; The value ()
    (type $unit (struct)))

  ;; An unlimited integer: 1 if it is negative, and its magnitude in base 2^32, the least significant digit first
  ;; and without leading zeros. Zero has no digits and is not negative.
  (type $magnitude (array (mut i32)))
  (type $bigint (struct
    (field $negative i32)
    (field $digits (ref $magnitude))))

  ;; A list that is not empty.
  (type $cell (struct
    (field $head eqref)
    (field $tail (mut (ref null $cell)))))

  ;; Written only while the host describes a type; see `define_descriptor`.
  (type $strings (array (mut (ref $string))))
  (type $values (array eqref))
  (rec
    ;; What an object is.
    (type $descriptor (struct
      (field $kind i32) ;; ObjectKind
      (field $type_name (ref $string)) ;; without its module; empty for a tuple
      (field $case_name (ref $string)) ;; empty if there are no cases
      (field $case_number i32) ;; in the order of declaration, from 0; `Some` and `Ok` are 0
      (field $field_names (ref $strings)) ;; an empty one for a field without a name
      (field $unpack (ref $unpack))))
    ;; What all objects start with.
    (type $object (sub (struct (field $descriptor (ref $descriptor)))))
    ;; Gives the fields of an object with this descriptor, numbers in their boxes.
    (type $unpack (func (param (ref $object)) (result (ref $values)))))

  ;; The structs of the objects that the host makes, by what their fields hold: the same types as generated code
  ;; has for them. ObjectLayout in ../Values.hpp numbers them in this order.
  (type $object_empty (sub final $object (struct (field (ref $descriptor)))))
  (type $object_value (sub final $object (struct (field (ref $descriptor)) (field eqref))))
  (type $object_number (sub final $object (struct (field (ref $descriptor)) (field i64))))
  (type $object_error (sub final $object (struct (field (ref $descriptor)) (field i64) (field eqref))))
  (type $object_3_values (sub final $object (struct
    (field (ref $descriptor)) (field eqref) (field eqref) (field eqref))))
  (type $object_date_time (sub final $object (struct
    (field (ref $descriptor))
    (field i64) (field i64) (field i64) (field i64) (field i64) (field i64) (field i64))))
  (type $object_8_values (sub final $object (struct
    (field (ref $descriptor))
    (field eqref) (field eqref) (field eqref) (field eqref)
    (field eqref) (field eqref) (field eqref) (field eqref))))
  (type $object_process (sub final $object (struct
    (field (ref $descriptor))
    (field i64) (field i64) (field eqref) (field f64) (field eqref) (field eqref))))

  ;; A mutable reference.
  (type $ref (struct
    (field $content (mut eqref))
    ;; While it is being printed, the number of the call of `to_text` that does so; new ones have 0.
    (field $printed_by (mut i32))))

  ;; A `Buffer`, see buffers.wat. With the kind 0, the first $count of $items are its elements, and the others are null.
  ;; With another one, they stand in the shared memory.
  (type $slots (array (mut eqref)))
  (type $growing (struct
    (field $items (mut (ref $slots)))
    (field $count (mut i32))
    (field $kind (mut i32))
    (field $address (mut i32)))) ;; 0 if it has no block

  ;; A function value.
  (type $function (sub (struct
    (field $arity i32)
    (field $code (ref func)))))
  ;; Its generic entry, by the number of arguments. Without any it is that of a `lazy` or `seq`.
  (type $code_0 (func (param (ref $function)) (result eqref)))
  (type $code_1 (func (param (ref $function) eqref) (result eqref)))
  (type $code_2 (func (param (ref $function) eqref eqref) (result eqref)))
  (type $code_3 (func (param (ref $function) eqref eqref eqref) (result eqref)))
  (type $code_4 (func (param (ref $function) eqref eqref eqref eqref) (result eqref)))
  (type $code_5 (func (param (ref $function) eqref eqref eqref eqref eqref) (result eqref)))
  (type $code_6 (func (param (ref $function) eqref eqref eqref eqref eqref eqref) (result eqref)))
  (type $code_7 (func (param (ref $function) eqref eqref eqref eqref eqref eqref eqref) (result eqref)))
  (type $code_8 (func (param (ref $function) eqref eqref eqref eqref eqref eqref eqref eqref) (result eqref)))
  (type $arguments (array (mut eqref)))
  (type $code_many (func (param (ref $function) (ref $arguments)) (result eqref)))
  ;; A value that is computed when it is first forced.
  (type $lazy (struct
    ;; Computes it: a function without parameters, which no program can call itself. Null once it has done so. Not the value tells that,
    ;; as an empty list is null.
    (field $body (mut (ref null $function)))
    (field $value (mut eqref))
    ;; The $era in which $body is running; 0 if it is not.
    (field $computed_in (mut i32))))
  ;; A sequence: a function without parameters that gives a new $frame, which no program can call itself.
  (type $seq (struct (field $body (ref $function))))
  (rec
    (type $next (func (param (ref $frame)) (result (ref null $frame))))
    ;; A traversal. What the body keeps follows in fields that only $next knows.
    (type $frame (sub (struct
      (field $next (ref $next))
      (field $segment (mut i32)) ;; where $next goes on
      (field $element (mut eqref))))))
  ;; A function that already has its first arguments.
  (type $partial (sub final $function (struct
    (field $arity i32)
    (field $code (ref func))
    (field $target (ref $function))
    (field $given (ref $arguments)))))
  ;; The descriptors that the host has described, by their ObjectFormId; see `define_descriptor`.
  (type $descriptors (array (mut (ref null $descriptor))))
