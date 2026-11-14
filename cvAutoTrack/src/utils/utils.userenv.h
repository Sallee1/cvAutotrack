#pragma once

namespace TianLi::Utils::UserEnv
{
	/// 性能核（P 核）数量。
	/// 通过 CPU Set 的 EfficiencyClass 识别大小核：值越大性能越高（P 核一侧），
	/// 同档内的 SMT 逻辑处理器按物理核去重。非大小核架构下全部按 P 核统计。
	int get_performance_core_count();

	/// 物理核总数（不区分大小核）。
	int get_physical_core_count();

	/// 默认搜索线程上限：P 核数的一半，限制在 [1, 4]。
	int get_default_search_thread_limit();
}
