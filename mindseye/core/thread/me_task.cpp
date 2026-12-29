#include "me_task.h"
#include "core/me_string.h"
#include "core/thread/me_thread.h"
#include "core/me_log.h"

ME_DEFINE_LOG_CATEGORY(JobSystem);

void NamedWorkerInterface::scheduler_prologue(tf::Worker& w)
{
    StringView workerName = StringFormatTmp(STRING_FMT " %i", STRING_VAARGS(namePrefix), w.id());
    meThreadSetName(workerName.cstr());
}

void NamedWorkerInterface::scheduler_epilogue(tf::Worker& w, std::exception_ptr ptr)
{

}
