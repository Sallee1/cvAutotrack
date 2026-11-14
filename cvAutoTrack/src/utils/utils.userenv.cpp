#include "pch.h"
#include "utils.userenv.h"

#include <set>
#include <utility>
#include <vector>

namespace TianLi::Utils::UserEnv
{
	namespace
	{
		int count_performance_cores_impl()
		{
			ULONG length = 0;
			::GetSystemCpuSetInformation(nullptr, 0, &length, ::GetCurrentProcess(), 0);
			if (length == 0)
				return 0;

			std::vector<BYTE> buffer(length);
			if (!::GetSystemCpuSetInformation(
				reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(buffer.data()),
				length, &length, ::GetCurrentProcess(), 0))
				return 0;

			// 第一遍：找出最高性能档位
			BYTE max_efficiency = 0;
			bool has_entry = false;
			for (ULONG offset = 0; offset + sizeof(DWORD) <= length;)
			{
				const auto* info = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(buffer.data() + offset);
				if (info->Size == 0 || offset + info->Size > length)
					break;
				if (info->Type == CpuSetInformation)
				{
					if (!has_entry || info->CpuSet.EfficiencyClass > max_efficiency)
						max_efficiency = info->CpuSet.EfficiencyClass;
					has_entry = true;
				}
				offset += info->Size;
			}
			if (!has_entry)
				return 0;

			// 第二遍：同一物理核的 SMT 逻辑处理器共享 (Group, CoreIndex)，按物理核去重
			std::set<std::pair<WORD, BYTE>> cores;
			for (ULONG offset = 0; offset + sizeof(DWORD) <= length;)
			{
				const auto* info = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(buffer.data() + offset);
				if (info->Size == 0 || offset + info->Size > length)
					break;

				if (info->Type == CpuSetInformation && info->CpuSet.EfficiencyClass == max_efficiency)
					cores.emplace(info->CpuSet.Group, info->CpuSet.CoreIndex);

				offset += info->Size;
			}
			return static_cast<int>(cores.size());
		}

		int count_physical_cores_impl()
		{
			DWORD length = 0;
			::GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &length);
			if (length == 0)
				return 0;

			std::vector<BYTE> buffer(length);
			if (!::GetLogicalProcessorInformationEx(
				RelationProcessorCore,
				reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buffer.data()),
				&length))
				return 0;

			int count = 0;
			for (DWORD offset = 0; offset + sizeof(DWORD) <= length;)
			{
				const auto* info = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data() + offset);
				if (info->Size == 0 || offset + info->Size > length)
					break;
				if (info->Relationship == RelationProcessorCore)
					++count;
				offset += info->Size;
			}
			return count;
		}
	}

	int get_performance_core_count()
	{
		return count_performance_cores_impl();
	}

	int get_physical_core_count()
	{
		return count_physical_cores_impl();
	}

	int get_default_search_thread_limit()
	{
		int p_cores = get_performance_core_count();
		if (p_cores <= 0)
			p_cores = get_physical_core_count();
		if (p_cores <= 0)
			p_cores = static_cast<int>(::GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));

		return std::clamp(p_cores / 2, 1, 4);
	}
}
