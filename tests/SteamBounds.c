#include <assert.h>
#include "SteamKeys.c"
void TvLog(const wchar_t* fmt, ...){ }
BOOL XboxModeQuery(void){abort();}
BOOL XboxModeAvailable(void){abort();}
int DisplayFakeMode(void){return 1;}
BOOL TvStreamHookIsSet(void){abort();}
BOOL StreamPending(void){abort();}
static void CheckGeometry(RECT viewport, RECT client, BOOL expected)
{
    PICTURE_BOUNDS b={0}; b.Client=client; b.Screen=viewport;
    assert(PictureFits(&b)==expected);
}
int main(void){
    RECT tablet = {0,0,2560,1600}, tv = {0,0,3840,2160};
    CheckGeometry(tablet,(RECT){-640,-280,3200,1880},FALSE);
    CheckGeometry(tablet,tablet,TRUE);
    CheckGeometry(tv,tablet,FALSE);
    CheckGeometry(tv,tv,TRUE);
    CheckGeometry(tablet,(RECT){-5,0,2555,1600},FALSE);
    CheckGeometry(tablet,(RECT){-1,1,2559,1601},TRUE);
    CheckGeometry((RECT){-3040,0,0,1904},(RECT){-3040,0,0,1904},TRUE);
    CheckGeometry(tablet,(RECT){0,0,3040,1904},FALSE);
    CheckGeometry(tv,(RECT){0,0,2560,1440},FALSE);
    assert(!SteamFitBigPicture(NULL));
    PICTURE_SYNC sync={0};
    PictureTransition(&sync,FALSE,PICTURE_NONE,100);
    assert(!sync.Pending); // manual desktop Big Picture is left alone
    PictureTransition(&sync,TRUE,PICTURE_NONE,200);
    assert(sync.Pending && sync.Xbox && sync.Due==2700);
    PictureTransition(&sync,TRUE,PICTURE_NONE,900);
    assert(sync.Due==2700); // stable observations never restart the timer
    PictureTransition(&sync,FALSE,PICTURE_PAUSE,950);
    assert(!sync.Pending);
    PictureTransition(&sync,TRUE,PICTURE_NONE,1000);
    assert(!sync.Pending); // instant reconnect keeps the same mode
    PictureTransition(&sync,FALSE,PICTURE_NONE,4000);
    assert(sync.Pending && !sync.Xbox && sync.Due == 5000);
    PictureTransition(&sync,TRUE,PICTURE_NONE,4500);
    assert(sync.Pending && sync.Xbox && sync.Due == 7000);
    puts("PASS: desktop, entry, suspend, reconnect, manual exit and rapid re-entry");
    puts("PASS: cropped 4K window, TV, alternate sizes, offset, DPI rounding, guard");
    return 0;
}
