#include "pthread_impl.h"

#ifdef MEW4G_NO_CANCELLATION
#undef pthread_testcancel
#endif

static void dummy()
{
}

weak_alias(dummy, __testcancel);

void __pthread_testcancel()
{
	__testcancel();
}

weak_alias(__pthread_testcancel, pthread_testcancel);
