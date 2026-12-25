---
title: Grammar
description: The syntax of files in a formal notation.
---

# Grammar

This page describes what the parser of `endo check` accepts in files. The other pages explain what it means. The
rules for [indentation](#layout) stand in words, because they do not fit the notation.

| Notation | Meaning |
|---|---|
| `"let"` | this text |
| `Expr` | another rule |
| `A B` | one after the other |
| `A \| B` | one of them |
| `[ A ]` | may be missing |
| `{ A }` | any number of times, also never |
| `(* … *)` | a remark |

## Files

```ebnf
File        = [ Uses ] { Statement } ;
Uses        = "uses" ( "none" | Effect { "," Effect } ) ;
Effect      = Name { "." Name } [ Number ] ;

Statement   = Let | Property | TypeDef | Module | Import | Open
            | For | While | "break" | "continue" | "yield" [ "!" ] Expr
            | "assert" Operators
            | "assume" Operators "because" Text
            | Expr ;

Import      = "import" ModuleName ;
Open        = "open" ModuleName [ "with" "(" Name { "," Name } ")" ] ;
Module      = "module" Name "=" Block ;
ModuleName  = Name { "." Name } ;
```

- `Uses` at the start stands only in scripts and session files.
- `Import`, `Open`, `Module`, `TypeDef` and `Property` stand only at the top level of a file or in a `Module`. The
  block of a `Module` has only definitions.
- `break` and `continue` stand only in loops, and `yield` only in `seq`.
- `Name` in `Module` and `ModuleName` begins with a capital letter.

## Definitions

```ebnf
Let         = "let" { Modifier } Binding { "and" Binding } ;
Modifier    = "mut" | "use" | "manual" | "rec" | "private" | "export" ;
Binding     = ( Name { Parameter } | Pattern ) [ ":" Type ] { Clause } "=" Block ;
Parameter   = [ "..." ] ( Name | "(" Pattern [ ":" Type ] ")" | "(" ")" | ListPattern | RecordPattern ) ;

Clause      = Uses
            | "requires" Condition
            | "ensures" Condition
            | "decreases" Condition ;
Condition   = Operators ;

Property    = "let" [ "private" ] Name "with" Accessor [ "and" Accessor ] ;
Accessor    = ( "get" "(" ")" | "set" Parameter ) [ ":" Type ] { Clause } "=" Block ;
```

- Of the modifiers, one of `mut`, `use` and `manual` is possible, one of `private` and `export`, and `rec`.
- `mut`, `rec` and `export` need a name, no pattern.
- The clauses stand in this order. `requires` and `ensures` can be repeated.
- `...` belongs to the last parameter.

## Types

```ebnf
Type        = PlainType [ "where" Condition ] ;
PlainType   = TypeOperand { "->" TypeOperand } [ Uses ] ;
TypeOperand = "(" Name ":" Type ")" | TypeAtom ;
TypeAtom    = TypeName [ "<" TypeArg { "," TypeArg } ">" ]
            | TypeVariable
            | "(" ")"
            | "(" Type { "," Type } ")" ;
TypeArg     = TypeAtom | Number | "(" Expr ")" ;
TypeName    = Name { "." Name } | "lazy" | "seq" ;
TypeVariable = "'" Name ;

TypeDef     = [ "gc" ] "type" Name [ "<" TypeParam { "," TypeParam } ">" ] "=" TypeBody [ "where" Condition ] ;
TypeParam   = TypeVariable [ ":" Type ] ;
TypeBody    = "{" Field { ";" Field } [ ";" ] "}"
            | [ "|" ] Case { "|" Case }
            | PlainType ;
Field       = Name ":" Type ;
Case        = Name [ "of" Part { "*" Part } ] ;
Part        = [ Name ":" ] TypeAtom ;
```

## Expressions

```ebnf
Expr        = Operators [ "<-" Expr ] ;
Operators   = Operand { Operator Operand } ;
Operand     = { "-" | "!" } Call ;
Call        = Postfix { Postfix } [ "?|" Expr ] ;
Postfix     = Atom { "." Name | "?." Name | "[" Expr "]" | "?" } ;

Atom        = Number | Text | "true" | "false" | Name | "_" | "unreachable"
            | "(" ")"
            | "(" Expr { "," Expr } ")"
            | "[" [ Expr { ( ";" | "," ) Expr } [ ";" | "," ] ] "]"
            | "[" Generator { Generator } Expr "]"
            | "{" FieldValue { ";" FieldValue } [ ";" ] "}"
            | "{" Expr "with" FieldValue { ";" FieldValue } [ ";" ] "}"
            | "{" Statement { ";" Statement } "}"
            | If | Match | Try | LetIn | Function | Lazy | Sequence | Command ;

FieldValue  = Name [ "=" Block ] ;
Generator   = "for" Pattern "in" Expr [ "when" Operators ] "->" ;

If          = "if" Operators "then" Block
              { "elif" Operators "then" Block } [ "else" Block ] ;
Match       = "match" Operators { "," Operators } "with" Arm { Arm } ;
Arm         = "|" Pattern [ "when" Operators ] "->" Block ;
Try         = "try" Block ( "with" Arm { Arm } | "finally" Block ) ;
LetIn       = Let "in" Block ;
Function    = "fun" Parameter { Parameter } [ ":" Type ] "->" Block ;
Lazy        = "lazy" ( Call | Block ) ;
Sequence    = "seq" "{" [ Statement { ";" Statement } ] "}" ;

For         = "for" Pattern "in" Operators "do" LoopBody ;
While       = "while" Operators "do" LoopBody ;
LoopBody    = { "invariant" Condition | "decreases" Condition } Block ;
```

- `Block` is described under [Layout](#layout).
- `Operator` is one of the operators with two sides. All of them, and which one comes first, are in the table under
  [Which operator comes first](operators-and-pipelines.md#which-operator-comes-first). `a .. b` and `a .. step .. b`
  make a range.
- `not` is a function and no operator: `not x` is a call.
- The `[` of `xs[i]` touches what stands in front of it. With a space, it starts a list.
- A sign directly in front of a `**` is an error.
- In a list, the elements are separated by `;` or by `,`, but not by both.
- The type of the result behind `fun` has no `->` in it without parentheses.

## Patterns

```ebnf
Pattern     = PatternTuple { "|" PatternTuple } ;
PatternTuple = Element { "," Element } ;
Element     = PatternAtom { "::" PatternAtom } [ "as" Name ] ;
PatternAtom = "_" | Name | Number | Text | "true" | "false"
            | CaseName [ PatternAtom ]
            | "(" ")" | "(" Pattern ")"
            | ListPattern | RecordPattern ;
CaseName    = Name { "." Name } ;
ListPattern = "[" [ ItemPattern { ";" ItemPattern } [ ";" ] ] "]" ;
RecordPattern = "{" FieldPattern { ";" FieldPattern } [ ";" ] "}" ;
FieldPattern = "_" | Name [ "=" ItemPattern ] ;
ItemPattern = Element { "|" Element } ;
```

A `CaseName` begins with a capital letter, or its last part does. Every other name is a new name for the value. A
number can have a sign.

## Commands

```ebnf
Command     = "&" [ Variables ] Program { "|" Stage } ;
Variables   = "{" Name "=" Expr { ";" Name "=" Expr } [ ";" ] "}" ;
Stage       = Program | "(" Expr ")" ;
Program     = Word { Argument | Redirect } ;
Argument    = Word | "(" Expr ")" | "..." Name | "..." "(" Expr ")" ;
Redirect    = ( "<" | ">" | ">>" | "2>" | "2>>" | "&>" | "&>>" ) ( Word | "(" Expr ")" )
            | "2>&1" ;
Word        = WordPart { WordPart } ;         (* the parts touch each other *)
WordPart    = BareText | Text ;
```

`BareText` is everything up to a space, a line break, a quote or one of `|`, `<`, `>`, `(`, `)`, `;` and `&`. What
`*`, `?`, `[…]`, `{…}` and `~` mean in it is described under [Arguments](command-execution.md#arguments). In the
head of an `if`, `match`, `for` or `while`, a command stands in parentheses.

## Words, Numbers and Texts

```ebnf
Name        = NamePart { "-" NamePart } ;                           (* no reserved word *)
NamePart    = ( Letter | "_" ) { Letter | Digit | "_" } ;
Number      = Digits [ Unit ]
            | Digits "." Digits [ Exponent ] [ Unit ]
            | Digits Exponent
            | "0x" HexDigits | "0o" OctalDigits | "0b" BinaryDigits ;
Exponent    = ( "e" | "E" ) [ "+" | "-" ] Digits ;
Unit        = "B" | "KB" | "MB" | "GB" | "TB" | "ms" | "s" | "min" | "h" ;
Text        = '"' { Character | Escape } '"'
            | "'" { Character } "'"
            | '$"' { Character | Escape | "{{" | "}}" | "{" Expr "}" } '"' ;
Escape      = "\" ( '"' | "\" | "n" | "t" | "r" | "$" | "u{" HexDigits "}" ) ;
```

Behind a `-`, a `NamePart` starts with a letter from A to Z, large or small.

The [reserved words](lexical-elements.md#reserved-words) and the comments are listed under Lexical elements.

## Layout

A `Block` is one of these:

- a statement on the same line, behind the `=`, `then`, `->`, `do` or whatever it belongs to;
- one or more statements in the next lines, indented more than the line that they belong to, and all in the same
  column. The value of the block is its last statement.

The other rules:

- A new statement starts in the column of the one before it. A line that is indented more continues the statement
  above it.
- `;` separates statements on one line.
- An operator at the start of a line continues the line above if it is indented more than the statement. `|>`, `&&`
  and `||` can also stand in the column of the statement.
- The arms of a `match` or `try` that start a line stand in one column. That can be the column of the `match`
  itself.
- `else` and `elif` at the start of a line are not further left than their `if`.
- Inside of parentheses, brackets and braces, lines can break anywhere between the parts.
- In braces, a new line can stand in place of a `;`. In a list, it cannot.
