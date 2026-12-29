
#include "me_transform.h"
#include "core/me_log.h"

ME_DEFINE_LOG_CATEGORY(Transform);


bool BoundingBox::Intersects(const BoundingBox& other) const
{
	return (min.x <= other.max.x && max.x >= other.min.x) &&
		(min.y <= other.max.y && max.y >= other.min.y) &&
		(min.z <= other.max.z && max.z >= other.min.z);
}


bool meTransformSystem::Init(EngineContext*)
{
    return true;
}

void meTransformSystem::Tick(meTickContext& ctx)
{
    // idea in the future is to have this resolve any dirty parent-child transforms
}
