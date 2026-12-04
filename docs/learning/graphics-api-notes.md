# 底层图形 API 知识笔记

记录讨论中值得沉淀的图形 API 概念：它解决什么问题、关键机制是什么、哪些边界容易混淆。
以 Vulkan 为起点，后续在实际讨论到 D3D12 或移动端差异时补充对照。

## 记录范围

- 按知识主题合并更新，保留可迁移的原理与必要示例，不逐条收录提问或对话。
- 不收录 C++ 通用写法、IDE/CMake 配置、项目文件位置、模块命名、开发进度等工程细节。
- 不建立个人“理解画像”，不推断掌握程度。需要深化的具体机制归到对应知识点下。
- 项目实现可作为讲解例子，但不能把某个示例的选择写成 Vulkan 的普遍要求。
- 后续解释相关概念前参考本笔记；只有产生值得保留的新原理、澄清或 API 差异时才更新。

## 1. API、Loader 与驱动

Vulkan API 定义应用与实现之间的调用契约。Loader 负责发现实现并分发调用，驱动负责面向具体 GPU
实现这些操作。启用的 Layer 可以参与调用链，例如进行有效性检查。

SDK 提供开发和调试工具；安装完整 SDK 与运行 Vulkan 程序是两件事。运行仍需要可用的 Vulkan 实现，
应用依赖的 Loader、Layer 等组件也必须满足运行条件。API 名称或版本声明不等于 GPU 支持所有特性。

## 2. Vulkan 对象的职责与依赖

| 对象 | 解决的问题 |
| --- | --- |
| `VkInstance` | 建立应用的 Vulkan 上下文，枚举物理设备，承载实例级能力 |
| `VkPhysicalDevice` | 表示物理设备及其特性、限制、内存类型和队列族能力 |
| `VkDevice` | 建立逻辑设备，启用所需设备特性，创建和管理设备级资源 |
| `VkQueue` | 接收提交的工作；不同队列族提供不同能力，呈现支持还与 Surface 有关 |
| `VkSurfaceKHR` | 表示与平台呈现目标的连接，不负责创建 Device 或执行绘制 |
| `VkSwapchainKHR` | 提供一组可获取、渲染和呈现的图像，并参与呈现系统的协调 |

创建一个对象需要另一个对象，不代表前者拥有后者。生命周期要同时考虑 API 的对象依赖和在途 GPU 使用；
CPU 不再访问某个句柄，不意味着可以立即销毁 GPU 仍在使用的资源。

## 3. 资源对象与内存分配

`VkBuffer` 描述大小和用途，`VkDeviceMemory` 提供底层存储，绑定操作把两者连接起来。
创建 Buffer 本身不等于已准备好可用的存储；分配时还要满足资源的大小、对齐和兼容内存类型要求。
这种分离允许应用管理分配策略，在满足绑定约束时让多个资源使用同一大块分配的不同区域。

`HOST_VISIBLE` 表示主机可映射访问；`HOST_COHERENT` 影响主机与设备之间是否需要显式 Flush/Invalidate。
**Coherent 不等于同步完成**，也不允许 CPU 随意覆盖 GPU 正在读取的数据。
`DEVICE_LOCAL` 与 `HOST_VISIBLE` 并不互斥，不能简单把它们理解为“显存”和“系统内存”二选一。

Staging 上传把 CPU 写入位置与 GPU 长期使用位置分开：CPU 写可映射的临时 Buffer，GPU 通过 Copy
把数据移入目标 Buffer。需要分别解决三个问题：非 coherent 主机写入要 Flush；Copy 写入到后续
顶点／索引读取要建立内存依赖；CPU 释放临时 Buffer 和命令资源前要确认 GPU 已完成使用。
Fence 等待不能代替 Flush 或 GPU 内存依赖，Barrier 也不能代替 CPU 对完成状态的确认。

Readback 是反向路径：GPU Copy 到可映射的目标，建立 transfer-write 到 host-read 的依赖，
等待完成后，对非 coherent 内存 Invalidate，再由 CPU 读取。Flush/Invalidate 的范围必须满足
`nonCoherentAtomSize` 规则；对单独分配且无并发访问的内存，映射整个分配并使用 offset 0 /
`VK_WHOLE_SIZE` 是一种起步策略。多个子分配共享底层内存时，不能直接照搬整块内存的操作范围。
资源的逻辑字节数与原生分配大小也要区分：内存需求有对齐约束，不代表每次 Buffer Copy 都要额外补齐。

VMA 将多个资源的 allocation 放入较大的 `VkDeviceMemory` block，按资源要求处理内存类型、
对齐和分配；某些资源也可能单独分配。**allocation 的大小与 block 的保留大小不同**：释放资源后，
分配器仍可保留空闲 block 供复用，不能仅凭保留内存未归零就判定资源泄漏。

使用 VMA 映射时，返回的指针已指向 allocation 起点；Flush/Invalidate 的偏移也相对此 allocation。
不应再加一次它在 block 内的 offset。VMA 会处理底层范围与 atom 对齐，但不会替应用补上 GPU Barrier、
等待 Fence 或判断何时销毁资源。`AUTO` 分配需要明确 CPU 访问意图：顺序写适合上传，随机访问适合回读；
实际 memory type 碰巧带有 `HOST_VISIBLE` 不等于分配时已声明可映射。
参见 [VMA：映射与缓存管理](https://gpuopen-librariesandsdks.github.io/VulkanMemoryAllocator/html/memory_mapping.html)。

持久映射（Persistent Mapping）让 CPU 映射在 allocation 生命周期内保持有效，适合反复写入的
上传存储。VMA 的 `MAPPED_BIT` 返回 allocation 起始地址，并持有自动映射引用；额外调用的
Map/Unmap 必须配对，但不能手动 Unmap 这次自动引用。资源 owner 移动时，映射地址应与 allocation
一起转移，旧 owner 清空；这里只是移动 C++ 所有权，没有搬运显存或像素。

映射长期有效不等于 CPU 与 GPU 可以同时访问同一范围。写后 Flush、读前 Invalidate 的缓存规则，
以及 GPU 在途使用的完成条件依然存在。持久映射减少应用反复 Map/Unmap 的需要；实际性能收益
还要测量，不能从接口调用减少直接推断帧率提升。保留受控的读写入口，可以继续检查范围和访问
意图，避免裸指针绕过这些约束。

Staging 不是所有硬件上的唯一选择。统一内存架构或 host-visible/device-local 内存可能允许直接写入；
是否值得增加一次 Copy，需要结合 CPU 访问方式、GPU 重用频率和带宽衡量。无论选哪条路径，都不能覆盖
GPU 仍在读取的范围；启动时阻塞上传与运行时多帧上传也需要不同的回收策略。

继续深入：部分非 coherent 范围的对齐、批量上传与完成后回收，以及独立显卡和统一内存的性能取舍。
参见 [Khronos：内存分配](https://docs.vulkan.org/guide/latest/memory_allocation.html)。

### 按提交批次复用上传存储

Upload Arena 可以把一块可映射 Buffer 划成多个上传范围：按需对齐并向前分配，写入和 Flush
成功后才返回范围供命令引用。容量不足时拒绝本次请求，既有范围继续有效；固定容量换来了
简单、可预测的生命周期，代价是调用者需要明确处理容量不足。

一种简单策略是让整批范围共用一次提交和完成条件：提交前完成所有 CPU 写入，封口后停止写入，
确认该提交完成并丢弃旧命令引用后，再把游标重置到起点。记录 Copy 命令没有保存源 Buffer 的
数据快照，因此只重置游标、覆盖旧字节，而不检查 GPU 完成状态，会改变尚未执行的 Copy 输入。

多个在途 Frame Slot 使用独立 allocation，便于把可写存储与仍被 GPU 使用的存储隔开。
非 coherent 内存还需考虑 `nonCoherentAtomSize`：VMA 的普通 allocation 之间保留 atom 隔离，
但同一 allocation 内自行划出的范围未必隔离。让这些范围统一在提交前写完、提交后冻结，
可避免在 GPU 使用某个范围时 Flush 与它共享 atom 的另一个范围。
参见 [VMA 缓存范围与 allocation 隔离](https://gpuopen-librariesandsdks.github.io/VulkanMemoryAllocator/html/memory_mapping.html)。

上传源与绘制目标有各自的使用期限。源 Buffer 的复制读取结束后，源范围才可复用；目标 Buffer
还会被后续顶点／索引读取使用，不能仅凭复制完成就覆盖目标。让每个在途 Slot 同时拥有独立的
上传源和几何目标，并用覆盖整次绘制提交的完成条件控制复用，是一种容易推理的起步方案。

对同一 Queue 的逐帧几何更新，目标 Buffer 的访问链是“上次顶点／索引读取 → 本次 Copy 写入
→ 本次顶点／索引读取”。前一段约束覆盖的时机，后一段让新数据对绘制可见。CPU 完成写入并按需
Flush 后再提交，提交操作提供主机写入到设备访问的保证；这不取消目标 Buffer 上 Copy→Draw 的
内存依赖。参见 [Khronos：上传与绘制同步示例](https://docs.vulkan.org/guide/latest/synchronization_examples.html)。

验证多批次在途的复用时，应先提交多个批次，再在复用对应 Slot 前等待；每次提交后立即等待会把
测试串行化，掩盖生命周期问题。各批次使用不同数据，并在覆盖同一 Slot 的回读结果前完成比较，
才能检测旧数据或跨 Slot 覆盖。GPU 可能很快完成，不能要求多个 Fence 在检查时都尚未触发；
提交顺序、完成证据和数据正确性才是验收依据。

Buffer 绑定对齐、上传游标对齐、索引绑定对齐与图像复制对齐是不同约束。
`vkCmdCopyBuffer` 没有一律按四字节对齐偏移或大小的要求；应按具体消费者和命令选择规则，
不能把某个顶点格式的对齐习惯推广到所有上传。
参见 [Vulkan Buffer Copy 有效性规则](https://docs.vulkan.org/refpages/latest/refpages/source/vkCmdCopyBuffer.html)。

### Image、ImageView 与 Sampler

Image 描述图像的格式、尺寸、mip 层数和用途，绑定的内存提供存储。ImageView 指定对哪些图像
子资源进行何种解释，例如某一段 mip 层；它引用 Image，不复制像素。Sampler 保存过滤、寻址和
LOD 规则，可以用于多个兼容图像，不拥有 Image 或 ImageView。资源组合交给 Shader 的绑定是另一步。

创建多层 mip 的 Image 只准备了存储；像素上传、mip 生成和采样前的布局转换仍需完成。
`initialLayout = UNDEFINED` 不能理解为像素已经清零，Sampler 创建成功也不能证明目标格式支持线性过滤。
普通 optimal-tiling Image 的实际存储大小和布局由实现决定，不能按 `width × height × 像素字节数`
直接计算其内存绑定要求或把它当作连续 CPU 像素数组。

让 View 在 Image 之前销毁、Image 在分配器和 Device 之前销毁，可以建立清楚的所有权边界；
这些 CPU 对象的销毁顺序仍需要以 GPU 已完成相关使用为前提。移动 C++ owner 可以保留原生句柄，
但覆盖一个已有资源的 owner 会释放旧资源，必须满足旧资源的生命周期要求。
参见 [Image 创建规则](https://docs.vulkan.org/refpages/latest/refpages/source/VkImageCreateInfo.html)、
[ImageView](https://docs.vulkan.org/refpages/latest/refpages/source/VkImageViewCreateInfo.html) 和
[Sampler](https://docs.vulkan.org/refpages/latest/refpages/source/VkSamplerCreateInfo.html)。

生成 mip 时，`vkCmdBlitImage` 需要源 mip 具备 `TRANSFER_SRC`、目标 mip 具备 `TRANSFER_DST`，
并且格式的 optimal-tiling features 同时支持 blit source、blit destination 和线性过滤。
每一层都要单独跟踪布局：上一层先转为 `TRANSFER_SRC_OPTIMAL`，目标层转为
`TRANSFER_DST_OPTIMAL`，blit 后再把已完成的源层转为 shader-read；最后一层也必须完成
同样的收尾转换。缺少能力时不能把未初始化的 mip 当成成功结果，CPU 生成链是明确的后备路径。
CPU 盒式过滤若直接平均 sRGB 字节会使中间色偏暗；RGB 应先解码到线性空间再平均并编码，
alpha 则直接在线性空间平均。GPU blit 与 CPU 参考值可能因实现的过滤细节略有差异，精确
逐字节验收应针对 CPU 路径，GPU 路径验证能力选择、同步、布局和非零输出。

### Buffer 与 Image 之间的像素传输

CPU 像素通常按行连续排列，optimal-tiling Image 的内部存储则由驱动安排。`vkCmdCopyBufferToImage`
负责按格式和复制区域把线性 Buffer 数据写入 Image，不能把它理解为直接复制到某个显存地址。
`VkBufferImageCopy` 的 `bufferRowLength`、`bufferImageHeight` 为 0 表示按复制区域紧密排列；
非零值的单位是 texel，不是字节。RGBA8 的紧密传输数据是 `width × height × 4` 字节，
这个数仍不等于 Image 的实际分配大小。乘法应先检查溢出，行宽也不能假定为某个固定对齐值。

上传后做 `Image → Readback Buffer → CPU` 的逐字节比较，可以单独证明传输路径，覆盖奇数宽度、
非方形尺寸和通道顺序。相同 RGBA8 格式的 Buffer/Image Copy 不做 sRGB 解码；采样时的颜色解释
属于另一环节。因此回读通过不能证明 Descriptor、Sampler、Shader 或最终画面已经正确。
参见 [Buffer/Image 复制区域](https://docs.vulkan.org/refpages/latest/refpages/source/VkBufferImageCopy.html)。

## 4. Shader、Pipeline 与 Pipeline Layout

Shader 描述可编程阶段的计算；Graphics Pipeline 把 Shader 与顶点输入、图元装配、光栅化、颜色输出等状态组合起来。
普通图形管线创建完成后，可销毁作为创建输入的 Shader Module；GPU 后续绘制使用的是创建好的 Pipeline。

Pipeline Layout 描述 Descriptor Set 和 Push Constant 的接口布局，不是顶点布局，也不是实际资源的容器。
动态状态允许部分值在命令录制时指定；例如动态 Viewport/Scissor 可以减少窗口尺寸变化导致的管线重建。
Dynamic Rendering 省去传统 Render Pass/Framebuffer 对象的创建需求，但没有消除附件格式兼容性和同步要求。

Descriptor Set Layout 声明 Shader 可访问的绑定槽、资源类型、数量和阶段；Descriptor Pool 提供分配容量，
Descriptor Set 保存一次具体绑定。对纹理采样，`combined image sampler` 把 ImageView 与 Sampler 一起写进
Descriptor Set。它们仍是独立对象，Set 不拥有 Image 或 View。Pipeline Layout 引用 Set Layout，
因此 Shader 声明、Set Layout、实际写入和绘制时绑定的 Set 必须相容。Descriptor 中声明的 Image Layout
还必须与采样时 Image 的真实布局一致；填入 `SHADER_READ_ONLY_OPTIMAL` 不能代替上传后的布局转换和内存依赖。
GPU 仍在使用某个 Set 时，不能随意改写它引用的描述符或销毁其资源；需要等待完成或使用明确允许的更新机制。

### 资源替换与最后一次使用

运行时换纹理可以采用“创建新版本，再切换绑定”的方式：新 Image 上传完成后，建立新的 View、Sampler
和 Descriptor Set；后续命令引用新版本，已经提交的命令继续使用旧版本。应用应把旧版本及其描述符依赖
作为一个整体保留，直到最后一次引用它的 GPU 工作完成。独立 Descriptor Pool 便于整体释放，代价是
每个版本多一个 Pool；扩大资源规模后可以再设计按完成进度回收的描述符分配器。

**上传完成不等于旧版本可以销毁。** 例如依次提交“使用旧纹理的帧 10 → 新纹理上传 → 仍使用旧纹理的帧 11”，
上传 Fence 完成只说明新纹理已准备好，不能证明帧 11 完成。切换时应保存旧版本最后一次成功提交的序号 11，
等 CPU 观察到对应完成进度后再释放。记录了命令但提交失败，不能据此伪造新的在途使用；Present 失败也不撤销
此前已成功提交的绘制。

非阻塞 Fence 查询得到 `VK_NOT_READY` 时，应保留上传资源并继续使用旧绑定；这不是失败。
回收队列满时也应保留所有旧资源并拒绝或推迟新请求，不能覆盖尚未完成的条目。查询、布局转换、GPU 可见性
与对象销毁分别承担不同职责，不能互相替代。参见
[vkGetFenceStatus](https://docs.vulkan.org/refpages/latest/refpages/source/vkGetFenceStatus.html) 和
[Descriptor Pool 销毁条件](https://docs.vulkan.org/refpages/latest/refpages/source/vkDestroyDescriptorPool.html)。

继续深入：哪些状态适合固定在 Pipeline 中，哪些适合动态设置；Shader 资源接口如何与实际绑定的资源衔接。

## 5. 命令录制、提交与异步执行

调用 `vkCmdDrawIndexed` 是把绘制命令录入 CommandBuffer。通过 Queue Submit 提交后，GPU 才能执行这些工作；
提交函数返回不代表 GPU 已执行完毕。CommandBuffer 也不会自动复制它引用的全部资源数据。

资源准备、命令录制、GPU 执行可以处于不同进度。资源复用和销毁需要相应的完成条件，
不能用“CPU 已经走到下一帧”作为依据；多帧并行正是需要明确管理这些重叠生命周期的原因之一。

### 提交身份与完成进度

Fence 是可复用的同步对象，不是某一次提交的永久身份。两个 Frame Slot 可以交替复用两个 Fence，
但依次提交的工作仍需要各自的身份，例如 1、2、3。只有 Queue Submit 成功后才分配提交序号；
最初就处于 signaled 状态的 Fence，没有对应的历史提交，不能据此推进完成进度。

CPU 成功等待某次提交的 Fence 后，可以把该提交标记为已完成。同一 Queue 上，Submit 的 Fence
信号范围包含更早提交的命令及更早的信号操作，因此观察到序号 3 完成后，完成进度可以推进到 3；
随后再处理序号 2 的等待结果也不能使进度倒退。这个结论来自 Fence 的同步范围，不能泛化成
“GPU 按顺序完整执行每一个 Draw”，也不能直接套到另一条 Queue。
参见 [Vulkan Fence 信号范围](https://docs.vulkan.org/spec/latest/chapters/synchronization.html#synchronization-fences-signaling)。

完成序号记录的是 CPU 最近确认的进度，GPU 可能已经继续向前执行。使用 Timeline Semaphore 时，
可以直接把提交序号作为 GPU 要写入的值。图形队列以 `ALL_COMMANDS` 发出完成信号后，CPU 用
`vkGetSemaphoreCounterValue` 查询这个值。例如旧纹理最后由提交 41 采样，查到 40 时继续保留，
查到 41 后就可以回收，即使提交 42 还在使用新纹理。复用帧槽时，若它的最后使用值尚未达到，
才需要用 `vkWaitSemaphores` 等到目标值。提交失败不登记候选值，避免后续等待没有对应工作的序号。
参见 [Khronos Timeline Semaphore 示例](https://docs.vulkan.org/samples/latest/samples/extensions/timeline_semaphore/README.html)。

这类身份可以成为资源回收的依据：某个上传范围或资源最后被提交 N 使用，确认所属提交域的
完成进度达到 N，且没有其他未完成的使用后，才能复用或销毁。CPU 帧号、Swapchain Image 索引和
屏幕是否显示不是这个条件；Acquire/Present 资源也有自己的释放规则。多 Queue 时应分别跟踪
使用和完成依赖，不能把不同 Queue 的数字直接比较。完成判断仍不能替代 Barrier 或非 coherent
内存的 Flush/Invalidate。

### GPU 时间戳测量的区间

在同一图形队列的命令缓冲首尾写入时间戳，就可以测量两次 GPU 打点之间经过的时间。
这个区间可能包含流水线停顿。CPU 录制、独立提交的上传和呈现等待各有自己的时间范围。
帧槽复用时，先根据时间线确认上次提交完成，再读取该槽的两个值，最后重置查询位置供新帧使用。
把提交序号与耗时一起显示，就能知道延迟读回的结果属于哪一帧。

每个 tick 的纳秒数由设备的 `timestampPeriod` 给出，有效位数由队列族的 `timestampValidBits`
给出。测量区间短于计数器的一个回绕周期时，取无符号差值的有效低位，再乘以每 tick 的纳秒数并除以
1,000,000，即得毫秒。每 tick 为 2.5 ns 时，相差 400,000 tick 就是 1 ms。

## 6. 同步、图像布局与呈现

同步要区分**执行依赖**和**内存依赖**：规定操作先后，与让先前写入对后续访问可见，并不是同一件事。
Barrier 的阶段、访问范围和图像布局需要围绕真实的资源使用来设置。

新建纹理的一条典型路径是 `UNDEFINED → TRANSFER_DST_OPTIMAL → SHADER_READ_ONLY_OPTIMAL`：
先允许 Copy 写入，再让写入对后续 Shader 采样可见。这里布局描述用途，stage/access 描述执行和内存依赖，
二者不能互相替代。CPU 中记录一个“当前布局”值也不会执行转换，真正的转换发生在 GPU 执行 Barrier 时。
当前布局同样不能独自说明最后一次访问：纹理刚转为 Shader 只读布局，可能尚未被任何 Shader 读取。
测试若立即切换为传输源回读，依赖必须覆盖此前的上传写入和布局转换，而不能凭只读布局假定数据来自 Shader。
参见 [Khronos 同步示例](https://docs.vulkan.org/guide/latest/synchronization_examples.html)。

- Fence 可用于让 CPU 等待或查询与其关联的 GPU 提交完成。
- Semaphore 用于建立提交之间、或获取／渲染／呈现之间的依赖；Timeline Semaphore 还支持主机操作。
- Image Layout 描述图像在特定用途下的布局要求；布局转换需要与相关访问正确同步。
- Acquire、Render、Present 是不同环节。渲染提交完成，不等于呈现系统已释放相关资源，更不等于屏幕已显示这一帧。

`oldLayout = UNDEFINED` 允许丢弃旧像素内容，但不会取消与先前访问之间的同步要求；布局转换本身也需要排序。
例如，Acquire Semaphore 等待在 `COLOR_ATTACHMENT_OUTPUT` 时，后续布局转换 Barrier 的源阶段也可设为
`COLOR_ATTACHMENT_OUTPUT`，把“获取完成 → 布局转换 → 颜色附件写入”连成执行依赖链。
只设置 Barrier 的目标阶段并不能保证转换发生在 Semaphore 等待之后；源阶段 `NONE` 也不等于“自动等完前面的工作”。
这里等待的是先前访问结束，源访问掩码可以保持 `NONE`。参见
[Khronos：交换链获取与呈现同步示例](https://github.com/KhronosGroup/Vulkan-Docs/wiki/Synchronization-Examples#swapchain-image-acquire-and-present)。

窗口变化时，应根据哪些对象依赖尺寸、格式和呈现能力决定重建范围，而不是销毁整套渲染资源。
仅尺寸变化、颜色格式变化、暂时没有可绘制区域，需要分别处理。

继续深入：Fence、Semaphore、Barrier 各自覆盖的范围，以及渲染完成和呈现资源可复用之间的区别。
参见 [Khronos：同步](https://docs.vulkan.org/guide/latest/synchronization.html)。

### 独占 Buffer 在两个队列族之间交接

传输队列写完一段 Buffer 后，如果图形队列属于另一个队列族，并要读取这段独占资源，就要同时表达两件事。
先在传输队列记录 release，再在图形队列记录 acquire。两个屏障指定相同的 Buffer、字节范围、源队列族
和目标队列族。release 的源访问对应复制写入，acquire 的目标访问对应第一次读取。

两个队列各自执行提交。传输提交发出信号，图形提交等待这个信号，使 acquire 在 release 完成后执行。
中间无需 CPU 等待。CPU 要检查读回字节时，才需要等待图形提交完成并处理主机内存的可见性。
要测量并行收益，还需要在传输期间安排能独立执行的图形工作。

双 Buffer 持续上传时，上传 N+1 可以和绘制 N 同时推进。上传 N+2 会覆盖绘制 N 读取的同一个
Buffer，因此它必须等待绘制 N 归还所有权。上传队列和图形队列各自推进一条时间线，就可以让
每个提交只等待它依赖的那个批次。两条路径的整批完成耗时能说明这种调度的实际收益。要知道
复制引擎和图形引擎在哪些时段同时工作，还需要硬件队列时间线。

### Mip 生成与 LOD 选择是两个环节

生成 mip 为纹理准备逐级缩小的像素数据。采样时还要由 Shader 的采样指令选择 LOD，并满足
ImageView 可见的层范围和 Sampler 的 LOD 限制；只创建或填满多层 Image，不能证明绘制用了低层。

Fragment Shader 的隐式采样 `texture()` 根据 UV 在屏幕上的变化估计像素覆盖的纹理范围。
纹理在屏幕上缩小时，一个像素覆盖更多 texel，通常选择更高的 LOD 编号，即更低分辨率的 mip。
近似关系是 `LOD ≈ log2(每个屏幕像素覆盖的 texel 数)`。实际选择还受采样指令、LOD bias、
Sampler 限制、View 范围和过滤规则影响；各向异性、非均匀缩放等情况不能只用一个比例概括。
`textureLod()` 则显式给出 LOD，适合独立检查某层数据，不能证明隐式导数选择正确。
隐式导数采样需要满足 Shader 执行条件，例如避免非一致控制流中的未定义导数。
参见 [Vulkan 采样规则](https://docs.vulkan.org/spec/latest/chapters/textures.html)。

层内的 `minFilter/magFilter` 与层间的 `mipmapMode` 是独立选择。Nearest 层内采样仍可搭配
Linear mip 插值：先分别取相邻两层的 texel，再按 LOD 小数部分混合。最高层为 1x1 时，
采样显示平均颜色是合理结果；原图中的小标记已经参与降采样，不能继续要求它保持原形。

### Push Constants 与每次 Draw 的小量参数

Push Constants 通过命令录制传递少量 Shader 数据，Pipeline Layout 声明允许的字节范围和 Stage，
C++ 与 Shader 必须约定相同偏移和布局。`vkCmdPushConstants` 录制数据值，调用者的临时结构体
无需一直存活到 GPU 执行；CommandBuffer 及其引用的纹理等资源仍需满足各自的在途生命周期。
重新录制时初始值未定义，使用前应设置需要的范围。参见
[Khronos Push Constants 指南](https://docs.vulkan.org/guide/latest/push_constants.html)。

缩放、显式 LOD 等小量 Draw 参数适合采用这种路径：变化的是录入命令的数据，纹理像素和
Descriptor 绑定可以保持不变。它不替代纹理上传、资源同步，也不意味着可以安全修改在途
Uniform Buffer。后续 DX12 可用 Root Constants 表达类似需求，但布局、容量和更新规则要按
第二个 API 的真实约束设计，不能预先当成完全相同的接口。

## 7. GPU 捕获是怎样帮助验证的

运行日志只能说明应用走到了某个调用点；GPU 捕获把一帧中的 API 事件、资源、Pipeline 状态和输出图像保存下来，
可以检查实际录入的 Draw、绑定的 Shader、Render Target、Viewport 和资源读写关系。

一次 RenderDoc 调试应分成两个阶段：先由 RenderDoc 注入目标程序并生成 `.rdc`，再打开捕获分析事件。
因此“捕获失败”和“捕获后发现绘制错误”是两类不同问题：前者尚未获得 GPU 帧证据，不能据此判断 Vulkan 绘制逻辑错误。

典型的单 Draw 检查顺序是：

```text
capture → open_capture → list_events / list_draws
        → goto_event → get_pipeline_state / get_bindings
        → get_shader / export_render_target
```

`vkCmdDrawIndexed` 出现在事件列表中，只能证明捕获到了绘制命令；还要确认它有颜色附件、正确的 Shader 和有效的索引范围。
导出的 Render Target 或像素历史，才是对该 Draw 输出的独立检查。Validation Layer 日志则用于检查 API 使用是否合法，
它与画面是否正确是互补证据。
