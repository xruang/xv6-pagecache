

### 背景

#### 最初的xv6的read和write链路

```jsx
用户缓冲区 buf
    ↑↓ read()/write() 系统调用
内核文件系统
    ↑↓
buffer cache
    ↑↓
磁盘块
```

#### mmap lab完成的改进

`mmap()`调用后，先在进程里记录一段“文件到虚拟地址”的映射关系，但不马上读文件内容。链路如下

```jsx
mmap()
  ↓
只建立 VMA 记录
  ↓
用户第一次访问映射地址
  ↓
触发 page fault
  ↓
usertrap() 处理缺页异常
  ↓
根据 VMA 找到对应文件
  ↓
分配物理页
  ↓
从文件中 readi() 读入内容
  ↓
mappages() 建立页表映射
  ↓
用户程序继续运行
```

- 相应的实现`munmap()` ，根据 `addr` 找到进程的某个 `VMA`，解除映射并将内存内容写回文件。
- `fork()`创建进程时，子进程需要知道自己的mmap区域。
- `exit()`退出进程时，要解除所有mmap区域。

<aside>
 🗒️

### 背景

在mmap lab基础上，xv6的文件I/O主要经过block buffer cache，而 `mmap()` 通常是另一套路径，是把某个文件的内容映射到用户虚拟地址空间，当用户态读取触发缺页异常时，会重新分配一页。

所以read和mmap虽然都可以读取同一个文件的内容，但是链路不一致，容易重复缓存。

原始xv6普通文件的读取链路：

```jsx
user read(fd, buf, n)
        ↓
sys_read()
        ↓
fileread()
        ↓
readi(ip, user_dst, dst, off, n)
        ↓
ilock(ip)
        ↓
根据 off 找到文件逻辑块号
        ↓
bmap(ip, logical_block_no)
        ↓
得到磁盘块号 disk_block_no
        ↓
bread(dev, disk_block_no)
        ↓
buffer cache 查找 1KB block
        ↓
如果 miss，virtio_disk_rw() 从磁盘读入 buf->data
        ↓
memmove/copyout 到用户 buf
        ↓
brelse()
        ↓
iunlock(ip)
```

- 缓存单位是磁盘块，xv6 里通常是 `BSIZE = 1024`。
- 普通文件内容也缓存在 buffer cache 里。
- `read()` 每次都要从 buffer cache 拿 block，再拷贝到用户空间。
- `mmap` lab 里通常会另外 `kalloc()` 一个物理页，再 `readi()` 把文件内容读进去，所以会出现“双缓存:
- buffer cache 里有一份文件数据
- mmap 的物理页里又有一份文件数据
   </aside>

统一page cache后

```jsx
             ┌──────────────┐
read()  ───→ │              │ ───→ copyout 到用户 buffer
             │ page cache   │
mmap() ───→  │              │ ───→ mappages 到用户页表
             └──────────────┘
```

```jsx
user read(fd, buf, n)
        ↓
sys_read()
        ↓
fileread()
        ↓
pagecache_read(ip, user_dst, dst, off, n)
        ↓
计算 file page index
比如 off / PGSIZE
        ↓
pagecache_get(ip, page_index)
        ↓
page cache hit?
     ┌───────────────┐
     │ 是             │
     │ 直接使用该页   │
     └───────────────┘
        ↓
     copyout 到用户 buf

如果 miss：
        ↓
分配一个 4KB 物理页
        ↓
根据 inode 找到这 4KB 对应的几个磁盘块
        ↓
通过 bmap() 找到 disk block no
        ↓
通过 bread() / buffer cache 从磁盘读 block
        ↓
把多个 1KB block 拼进 4KB page
        ↓
插入 page cache
        ↓
copyout 到用户 buf
```

| 对比点                            | 原始 xv6                     | 统一 page cache 后               |
| --------------------------------- | ---------------------------- | -------------------------------- |
| 普通文件数据缓存在哪里            | buffer cache                 | page cache                       |
| 缓存单位                          | 1KB block                    | 4KB page                         |
| `read()`                          | 从 buffer cache copy 到用户  | 从 page cache copy 到用户        |
| `mmap()`                          | 另分配物理页，`readi()` 读入 | 直接映射 page cache 的物理页     |
| `read()` 和 `mmap()` 是否共享缓存 | 不共享                       | 共享                             |
| buffer cache 作用                 | 数据 + 元数据 + 日志         | 主要负责元数据、日志、底层块 I/O |