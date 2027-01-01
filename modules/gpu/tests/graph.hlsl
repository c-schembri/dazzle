struct Constants {
  uint target;
};

ConstantBuffer<Constants> constants : register(b0);

struct Order {
  uint first;
  uint count;
};

struct Single {
  uint index;
};

// Splits each order into single pieces of work.
[Shader("node")]
[NodeLaunch("broadcasting")]
[NodeDispatchGrid(1, 1, 1)]
[NumThreads(1, 1, 1)]
[NodeIsProgramEntry]
void Split(DispatchNodeInputRecord<Order> input, [MaxRecords(16)] NodeOutput<Single> Work)
{
  uint count = min(16, input.Get().count);
  ThreadNodeOutputRecords<Single> output = Work.GetThreadNodeOutputRecords(count);
  for (uint i = 0; i < count; ++i) {
    output.Get(i).index = input.Get().first + i;
  }
  output.OutputComplete();
}

[Shader("node")]
[NodeLaunch("thread")]
void Work(ThreadNodeInputRecord<Single> input)
{
  RWStructuredBuffer<uint> target = ResourceDescriptorHeap[constants.target];
  target[input.Get().index] = input.Get().index * 2 + 1;
}
