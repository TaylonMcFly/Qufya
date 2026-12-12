"""Optional offline check. Run with the same Python environment as the Safetensors profile."""
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

os.environ.update(CUDA_VISIBLE_DEVICES="", HF_HUB_OFFLINE="1", TRANSFORMERS_OFFLINE="1",
                  HF_HUB_DISABLE_TELEMETRY="1", TOKENIZERS_PARALLELISM="false")

import torch
from tokenizers import Tokenizer, models, pre_tokenizers
from transformers import GPT2Config, GPT2LMHeadModel, PreTrainedTokenizerFast


def check(folder):
    vocab = {"hello": 0, "world": 1, "<unk>": 2, "<end>": 3}
    words = Tokenizer(models.WordLevel(vocab, unk_token="<unk>"))
    words.pre_tokenizer = pre_tokenizers.WhitespaceSplit()
    tokenizer = PreTrainedTokenizerFast(tokenizer_object=words, unk_token="<unk>", eos_token="<end>")
    tokenizer.chat_template = "{% for m in messages %}{{ m['content'] }} {% endfor %}"
    tokenizer.save_pretrained(folder)
    model = GPT2LMHeadModel(GPT2Config(n_layer=1, n_head=1, n_embd=8, n_positions=32,
                             vocab_size=len(vocab), bos_token_id=3, eos_token_id=3, pad_token_id=3))
    # Tied zero logits make greedy decoding select vocabulary entry 0 deterministically.
    with torch.no_grad():
        model.get_output_embeddings().weight.zero_()
    model.save_pretrained(folder, safe_serialization=True)
    worker = Path(__file__).resolve().parents[1] / "ui" / "weights_worker.py"
    request = {"model": str(folder), "protocol": "text", "context": 32, "maximum": 4,
               "messages": [{"role": "user", "content": "world"}]}
    output = subprocess.run([sys.executable, "-I", "-B", "-u", str(worker)], timeout=120,
                            input=json.dumps(request).encode() + b"\n", stdout=subprocess.PIPE)
    events = [json.loads(line) for line in output.stdout.splitlines()]
    assert output.returncode == 0, events
    assert "".join(e.get("delta", "") for e in events).split() == ["hello"] * 4, events
    usage = events[-1]["usage"]
    assert usage["completion_tokens"] == 4 and usage["total_tokens"] == 5 and usage["finish"] == "length", usage
    print("PASS: CPU Safetensors text, four generated tokens, exact usage and length limit.")


if __name__ == "__main__":
    torch.set_num_threads(1)
    with tempfile.TemporaryDirectory() as tmp:
        check(Path(tmp))
