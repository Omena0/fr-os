#include <sound.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    static const sound_note_t notes[] = {
        {440, 110, 250},
        {523, 131, 250},
        {659, 165, 250},
        {784, 196, 250},
    };

    puts("sound_repro: before init");
    int rc = sound_init(22050);
    printf("sound_repro: after init rc=%d pid=%d\n", rc, (int)getpid());
    if (rc < 0)
        return 1;

    bool play_audio = argc < 2 || strcmp(argv[1], "idle") != 0;
    if (play_audio) {
        rc = sound_play(notes, sizeof(notes) / sizeof(notes[0]), true);
        printf("sound_repro: play rc=%d\n", rc);
        if (rc < 0) {
            sound_stop();
            return 1;
        }
    } else {
        puts("sound_repro: worker idle mode");
    }

    for (int frame = 0; frame < 20; frame++) {
        printf("sound_repro: heartbeat %d\n", frame);
        usleep(100000);
    }

    sound_stop();
    puts("sound_repro: stopped");
    return 0;
}
