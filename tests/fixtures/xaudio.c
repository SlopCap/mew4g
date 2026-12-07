#define COBJMACROS
#include <windows.h>
#include <xaudio2.h>
static void out(const char* s){DWORD w;WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),s,(DWORD)lstrlenA(s),&w,0);}
void entry(void){
    HRESULT hr; IXAudio2* xa=0; IXAudio2MasteringVoice* master=0; IXAudio2SourceVoice* src=0;
    WAVEFORMATEX wfx={0}; static float samples[4800*2];
    XAUDIO2_BUFFER buf={0};
    hr=XAudio2Create(&xa,0,XAUDIO2_DEFAULT_PROCESSOR);
    if(FAILED(hr)||!xa){out("xaudio create failed\n");ExitProcess(1);} 
    hr=IXAudio2_CreateMasteringVoice(xa,&master,2,48000,0,0,0,AudioCategory_GameEffects);
    if(FAILED(hr)||!master){out("xaudio master failed\n");ExitProcess(2);} 
    wfx.wFormatTag=WAVE_FORMAT_IEEE_FLOAT; wfx.nChannels=2; wfx.nSamplesPerSec=48000;
    wfx.wBitsPerSample=32; wfx.nBlockAlign=8; wfx.nAvgBytesPerSec=384000;
    hr=IXAudio2_CreateSourceVoice(xa,&src,&wfx,0,XAUDIO2_MAX_FREQ_RATIO,0,0,0);
    if(FAILED(hr)||!src){out("xaudio source failed\n");ExitProcess(3);} 
    for(int i=0;i<4800*2;i++) samples[i]=0.05f;
    buf.AudioBytes=sizeof(samples); buf.pAudioData=(const BYTE*)samples; buf.Flags=XAUDIO2_END_OF_STREAM;
    hr=IXAudio2SourceVoice_SubmitSourceBuffer(src,&buf,0);
    if(FAILED(hr)){out("xaudio submit failed\n");ExitProcess(4);} 
    {
        XAUDIO2_BUFFER bad={0};
        bad.pAudioData=(const BYTE*)0x10; bad.AudioBytes=4;
        if(SUCCEEDED(IXAudio2SourceVoice_SubmitSourceBuffer(src,&bad,0))){
            out("xaudio unmapped buffer accepted\n"); ExitProcess(6);
        }
    }
    hr=IXAudio2SourceVoice_Start(src,0,XAUDIO2_COMMIT_NOW);
    if(FAILED(hr)){out("xaudio start failed\n");ExitProcess(5);} 
    Sleep(250);
    IXAudio2SourceVoice_Stop(src,0,XAUDIO2_COMMIT_NOW);
    IXAudio2SourceVoice_DestroyVoice(src);
    IXAudio2MasteringVoice_DestroyVoice(master);
    IXAudio2_Release(xa);
    out("xaudio ok\n");
    ExitProcess(0);
}
