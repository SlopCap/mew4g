extern "C" void __stdcall ExitProcess(unsigned int code);

static volatile int state = 0;

struct Guard {
    ~Guard() { state |= 2; }
};

extern "C" void __stdcall entry(void) {
    try {
        Guard g;
        state |= 1;
        throw 42;
    } catch (int value) {
        if (value == 42 && (state & 1) && (state & 2))
            ExitProcess(0);
    }
    ExitProcess(3);
}
