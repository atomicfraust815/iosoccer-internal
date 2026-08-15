#include "features/sound.hpp"
#include "thirdparty/sounds/sounds_data.h"
#include <Windows.h>
#include <mmsystem.h>

#pragma comment(lib, "winmm.lib")

namespace Sound {

    void Play(Id id) {
        if (!bEnabled) return;
        const unsigned char* data = nullptr;
        switch (id) {
            case Rollover:     data = snd_buttonrollover;      break;
            case Click:        data = snd_buttonclick;         break;
            case ClickRelease: data = snd_buttonclickrelease;  break;
            case Activate:     data = snd_activate;            break;
        }
        if (!data) return;
        
        
        
        PlaySoundA(reinterpret_cast<LPCSTR>(data), nullptr,
                   SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
    }
}
