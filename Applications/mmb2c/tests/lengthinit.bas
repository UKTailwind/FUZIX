' DIM ... LENGTH n = (list): the '=' starts the initialiser, as cmd_dim
' splits it off, and is not a comparison with LENGTH's value.  PETSCII
' Robots' DIM hidden$(6) LENGTH 6 = (...) was refused while LENGTH took
' a whole expression, and Robots did not build.
Const W = 5
Dim hidden$(6) Length 6 = ("key", "bomb", "emp", "pistol", "plasma", "medkit", "magnet")
Dim keyz$(3) Length W = (" ", "SPADE", "HEART", "STAR")
Print hidden$(0); " "; hidden$(4); " "; hidden$(6)
Print keyz$(1); keyz$(3)
Print Peek(VarAddr keyz$(1)) - Peek(VarAddr keyz$(0))
