#ifndef GPT_R_KEYBOARD_H
#define GPT_R_KEYBOARD_H

int keyboard_irq_init(void);
int keyboard_take_interrupt(void);

enum {
    KEY_ESCAPE = 0x1b,
    KEY_UP = 0x100,
    KEY_DOWN,
    KEY_LEFT,
    KEY_RIGHT,
    KEY_INTERRUPT,
    KEY_SAVE,
    KEY_HOME,
    KEY_END,
    KEY_DELETE,
    KEY_F1,
    KEY_SWITCH_WINDOW,
    KEY_CUT,
    KEY_PASTE,
    KEY_UNDO,
    KEY_REDO,
    KEY_BACKTAB,
    KEY_FIND,
    KEY_FIND_NEXT,
    KEY_ADDRESS
};

enum { KEY_MOD_CTRL = 1, KEY_MOD_SHIFT = 2 };
unsigned int keyboard_modifiers(void);

struct keyboard_state {
    unsigned int shifts;
    int caps;
    int caps_down, alt_down;
    unsigned char accent;
    unsigned char pending;
    unsigned char extended;
    unsigned char pause_bytes;
};

/* Return zero when no decoded event is ready. */
unsigned int keyboard_poll(struct keyboard_state *keyboard);

/* Wait for any decoded event. */
unsigned int keyboard_wait(struct keyboard_state *keyboard);

#endif
