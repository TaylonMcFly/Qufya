"""One offline CPU inference request. Uses the Python environment selected by the user."""
import json
import os
import sys
import time
from pathlib import Path

os.environ.update(CUDA_VISIBLE_DEVICES="", HF_HUB_OFFLINE="1", TRANSFORMERS_OFFLINE="1",
                  TOKENIZERS_PARALLELISM="false", HF_HUB_DISABLE_TELEMETRY="1")


def emit(**fields):
    print(json.dumps(fields, ensure_ascii=True), flush=True)


def main():
    request = json.loads(sys.stdin.buffer.readline())
    folder = Path(request["model"])
    if not (folder / "config.json").is_file() or not any(folder.glob("*.safetensors")):
        raise ValueError("Select a Transformers folder with config.json and Safetensors weights.")

    import torch
    from transformers import AutoModelForCausalLM, AutoTokenizer, TextStreamer

    torch.set_num_threads(min(6, os.cpu_count() or 1))
    options = dict(local_files_only=True, trust_remote_code=False)
    tokenizer = AutoTokenizer.from_pretrained(folder, **options)
    messages = request["messages"]
    rank = request["protocol"] == "reranker"
    if rank:
        query, separator, document = messages[-1]["content"].partition("\n")
        if not separator or not query.strip() or not document.strip():
            raise ValueError("Put the query on the first line and the passage below it.")
        messages = [{"role": "query", "content": query}, {"role": "document", "content": document}]
    prompt = tokenizer.apply_chat_template(messages, tokenize=False, add_generation_prompt=True)
    if not rank and messages[-1]["content"].strip() and messages[-1]["content"].strip() not in prompt:
        raise ValueError("The template omitted your message. Check the selected model role and chat template.")
    inputs = tokenizer(prompt, add_special_tokens=False, return_tensors="pt")
    count = inputs.input_ids.shape[1]
    maximum = request["maximum"]
    if request.get("context", 0) > 0:
        maximum = min(maximum, request["context"] - count)
    if maximum < 1:
        raise ValueError("Prompt exceeds the model context.")
    model = AutoModelForCausalLM.from_pretrained(folder, use_safetensors=True, **options).cpu().eval()
    limit = getattr(model.config, "max_position_embeddings", None)
    if limit:
        maximum = min(maximum, limit - count)
        if maximum < 1:
            raise ValueError("Prompt exceeds the checkpoint's context.")

    class Stream(TextStreamer):
        def on_finalized_text(self, text, stream_end=False):
            if text:
                emit(delta=text)

    started = time.monotonic()
    with torch.inference_mode():
        if rank:
            ids = [tokenizer.convert_tokens_to_ids(token) for token in ("no", "yes")]
            if None in ids or ids[0] == ids[1]:
                raise ValueError("The selected checkpoint does not support the Qwen yes/no ranking protocol.")
            # A reranker needs just the final position, even for a long passage.
            from inspect import signature
            options = {"logits_to_keep": 1} if "logits_to_keep" in signature(model.forward).parameters else {}
            logits = model(**inputs, use_cache=False, **options).logits[0, -1, ids].float()
            score = logits.softmax(dim=0)[1].item()
            emit(delta=f"Relevance · {score:.3f}")
            emit(usage={"prompt_tokens": count, "total_tokens": count, "finish": "stop"})
            return
        output = model.generate(**inputs, do_sample=False, max_new_tokens=maximum,
                                streamer=Stream(tokenizer, skip_prompt=True, skip_special_tokens=True))
    generated = output.shape[1] - count
    elapsed = time.monotonic() - started
    emit(usage={"prompt_tokens": count, "completion_tokens": generated, "total_tokens": count + generated,
                "elapsed_ms": round(elapsed * 1000), "finish": "length" if generated >= maximum else "stop"})


if __name__ == "__main__":
    try:
        main()
    except Exception as error:
        emit(error=f"{type(error).__name__}: {str(error)[:240]}")
        sys.exit(1)
