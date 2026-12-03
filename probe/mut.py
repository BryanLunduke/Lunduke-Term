import sys
f='src/vterm_session.cpp'; s=open(f).read(); m=sys.argv[1]
def rep(a,b):
    global s
    assert s.count(a)==1, (m, s.count(a)); s=s.replace(a,b)
if m=='F12': rep("""// it was in is over, though), so ESC 0xC3 [ is still a CSI (F12).
                csiState_ = 1;""","""// mut
                csiState_ = 0;""")
if m=='F13': rep("} else if (u >= 0x20 && u <= 0x2f) {\n                // Intermediates","} else if (c == '(' || c == ')') {\n                // Intermediates")
if m=='F14': rep("else if (static_cast<unsigned char>(c) >= 0x20 && c != 0x7f) csiState_ = 4;","else csiState_ = 4;")
if m=='F15': rep("""    feedRaw(bytes + done, i - done);
    done = i + 1;
    stringEscHeld_ = true;""","""    feedRaw(bytes + done, i + 1 - done);
    done = i + 1;
    stringEscHeld_ = false;""")
if m=='F15': rep("""                feedRaw("\\x1b", 1);
                stringEscHeld_ = false;""","""                if (stringEscHeld_) feedRaw("\\x1b", 1);
                stringEscHeld_ = false;""")
if m=='F16': rep("""ESC ] ... ESC BEL [ is a CSI (F16).
                csiState_ = 1;""","""mut
                csiState_ = 0;""")
if m=='F17': rep("if (!val->boolean && s->altScreen_) s->clearTopContinuation();","")
open(f,'w').write(s)
