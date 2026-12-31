# Security

Please do not open a public issue for a security problem. Use **Security → Report a vulnerability** on the GitHub page of
this repository, which only the maintainers can read. You will get an answer as soon as somebody has looked at it.

Of interest are, above all:

- a program without mistakes in it that reads or writes memory it does not own, although the compiler accepted it
- input that makes a compiled huz program read or write outside its memory
- a source file that makes the compiler itself do so

huz is experimental and has not been audited. It has no sandbox: `huz run` executes a program with all your rights, so
only run programs you trust. Fixes are made for the newest version only.
