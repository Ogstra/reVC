#include "common.h"

#include "Building.h"
#include "Streaming.h"
#include "Pools.h"
#include "ModelInfo.h"
#include "SimpleModelInfo.h"

void *CBuilding::operator new(size_t sz) throw() { return CPools::GetBuildingPool()->New();  }
void CBuilding::operator delete(void *p, size_t sz) throw() { CPools::GetBuildingPool()->Delete((CBuilding*)p); }

#ifdef FIX_BUGS
namespace ConstructionSiteLODFix
{
	static bool bInitialized = false;
	static bool bActivateFix = false;
	static int32 MI_BLDNGST2MESH = -1;
	static int32 MI_BLDNGST2MESHDAM = -1;
	static CSimpleModelInfo *LODngst2mesh_ModelInfo = nil;

	static void MatchModelIndices()
	{
		bInitialized = true;
		bActivateFix = false;
		MI_BLDNGST2MESH = -1;
		MI_BLDNGST2MESHDAM = -1;
		LODngst2mesh_ModelInfo = nil;

		CSimpleModelInfo *bldngst2mesh     = (CSimpleModelInfo*)CModelInfo::GetModelInfo("bldngst2mesh",    &MI_BLDNGST2MESH);
		CSimpleModelInfo *bldngst2meshdam  = (CSimpleModelInfo*)CModelInfo::GetModelInfo("bldngst2meshdam", &MI_BLDNGST2MESHDAM);
		CSimpleModelInfo *lodngst2mesh     = (CSimpleModelInfo*)CModelInfo::GetModelInfo("LODngst2mesh",    nil);
		CSimpleModelInfo *lodngst2meshdam  = (CSimpleModelInfo*)CModelInfo::GetModelInfo("LODngst2meshdam", nil);

		// Skip if a map mod already provides LODngst2meshdam
		if (lodngst2meshdam != nil)
			return;
		if (bldngst2mesh == nil || bldngst2meshdam == nil || lodngst2mesh == nil)
			return;

		bActivateFix = true;
		LODngst2mesh_ModelInfo = lodngst2mesh;
	}

	static void FixConstructionSiteLOD(int32 oldModelID, int32 newModelID)
	{
		if (!bActivateFix)
			return;

		if (oldModelID == MI_BLDNGST2MESH && newModelID == MI_BLDNGST2MESHDAM) {
			CSimpleModelInfo *dam = (CSimpleModelInfo*)CModelInfo::GetModelInfo(MI_BLDNGST2MESHDAM);
			if (dam != nil)
				LODngst2mesh_ModelInfo->SetRelatedModel(dam);
		} else if (oldModelID == MI_BLDNGST2MESHDAM && newModelID == MI_BLDNGST2MESH) {
			CSimpleModelInfo *intact = (CSimpleModelInfo*)CModelInfo::GetModelInfo(MI_BLDNGST2MESH);
			if (intact != nil)
				LODngst2mesh_ModelInfo->SetRelatedModel(intact);
		}
	}
}
#endif

void
CBuilding::ReplaceWithNewModel(int32 id)
{
#ifdef FIX_BUGS
	if (!ConstructionSiteLODFix::bInitialized)
		ConstructionSiteLODFix::MatchModelIndices();
	const int32 oldModelID = m_modelIndex;
#endif
	DeleteRwObject();

	if (CModelInfo::GetModelInfo(m_modelIndex)->GetNumRefs() == 0)
		CStreaming::RemoveModel(m_modelIndex);
	m_modelIndex = id;

	if(bIsBIGBuilding)
		if(m_level == LEVEL_GENERIC || m_level == CGame::currLevel)
			CStreaming::RequestModel(id, STREAMFLAGS_DONT_REMOVE);

#ifdef FIX_BUGS
	ConstructionSiteLODFix::FixConstructionSiteLOD(oldModelID, id);
#endif
}

bool
IsBuildingPointerValid(CBuilding* pBuilding)
{
	if (!pBuilding)
		return false;
	if (pBuilding->GetIsATreadable()) {
		int index = CPools::GetTreadablePool()->GetJustIndex_NoFreeAssert((CTreadable*)pBuilding);
#ifdef FIX_BUGS
		return index >= 0 && index < CPools::GetTreadablePool()->GetSize();
#else
		return index >= 0 && index <= CPools::GetTreadablePool()->GetSize();
#endif
	} else {
		int index = CPools::GetBuildingPool()->GetJustIndex_NoFreeAssert(pBuilding);
#ifdef FIX_BUGS
		return index >= 0 && index < CPools::GetBuildingPool()->GetSize();
#else
		return index >= 0 && index <= CPools::GetBuildingPool()->GetSize();
#endif
	}
}
