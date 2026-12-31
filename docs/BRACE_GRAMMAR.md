# Contextual brace recognition

The lexical operators of a shell terminate words without whitespace. Unquoted standalone opening and closing braces are different: they are reserved words recognized at the appropriate grammatical positions. A closing brace embedded in a word, passed to a program, or used as a redirection operand must not split the word or close a group. Quoted and escaped braces retain their word provenance.

The lexer therefore keeps braces in ordinary words. The parser recognizes an unquoted exact opening brace at command start and a closing brace only after a completed group list. A simple command without a list terminator consumes a following brace as an argument. A completed compound command can itself end the list before the closing brace; the syntax oracle checks this distinction. An empty group and a stray closing brace remain errors.

The standard runtime suite compares six valid command flows against /bin/sh using distinct disposable working directories and compares five syntax-only cases by success or failure. This is a scoped grammar correction, not a claim that all shell reserved words or expansion features implement the full POSIX specification.
