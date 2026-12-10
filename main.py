import asyncio
import io
import os
import re
import secrets
import time
import wave
import json
import math
from datetime import datetime, timezone
from zoneinfo import ZoneInfo
from urllib.request import urlopen

from fastapi import (
    FastAPI,
    File,
    Header,
    HTTPException,
    Request,
    UploadFile,
)
from fastapi.responses import JSONResponse, Response
from pydantic import BaseModel, Field

from openai import (
    AsyncOpenAI,
    APIConnectionError,
    APIStatusError,
)

api_key = os.getenv(
    "OPENAI_API_KEY",
    "",
).strip()

robot_token = os.getenv(
    "ROBI_TOKEN",
    "",
).strip()

if not api_key:
    raise RuntimeError(
        "Add OPENAI_API_KEY in Render Environment"
    )

if len(robot_token) < 24:
    raise RuntimeError(
        "ROBI_TOKEN must contain at least 24 characters"
    )

# Kõne tekstiks muutmine.
speech_model = os.getenv(
    "TRANSCRIBE_MODEL",
    "gpt-4o-mini-transcribe",
).strip()

# Küsimustele vastamine.
answer_model = os.getenv(
    "AI_MODEL",
    "gpt-4.1-mini",
).strip()

# Teksti ettelugemine.
speech_output_model = os.getenv(
    "TTS_MODEL",
    "gpt-4o-mini-tts",
).strip()

speech_voice = os.getenv(
    "TTS_VOICE",
    "coral",
).strip()

if not all(
    (
        speech_model,
        answer_model,
        speech_output_model,
        speech_voice,
    )
):
    raise RuntimeError(
        "Model names and TTS_VOICE must not be empty"
    )

client = AsyncOpenAI(
    api_key=api_key,
    timeout=45.0,
    max_retries=0,
)

app = FastAPI(
    title="Robi AI server",
    version="7-smart-voice",
)

# Kõnetuvastust, vastuse loomist ja kõnesünteesi
# töötlen ühe ühise järjekorra kaudu.
request_lock = asyncio.Lock()

max_audio_bytes = 1024 * 1024

# Viimane mikrofoni salvestus asub ajutiselt RAM-is.
last_audio = b""
last_audio_stage = ""

# Aktiveerimist eiran kõlari töötamise ajal.
voice_pause_until = 0.0

playback_max_seconds = 120.0
playback_tail_seconds = 4.0

# Tunnus aitab vältida seda, et vanema päringu lõpp
# muudaks kogemata uuema ettelugemise pausi.
playback_generation = 0


# ==========================================
# ROBI VASTAMISE JUHISED
# ==========================================

robi_instructions = """
Sa oled Robi, sõbralik lauapealne tehisintellektil põhinev assistent.

Vasta kasutaja küsimuse keeles.
Kui küsimus on vene keeles, vasta vene keeles ja kasuta kirillitsat.
Kui küsimus on eesti keeles, vasta eesti keeles.

Kasuta lihtsat ja arusaadavat sõnastust.
Vasta tavaliselt 1–3 lühikese lausega.
Hoia vastus üldjuhul alla 700 tähemärgi, et seda oleks mugav
väikesel ekraanil lugeda ja kõlari kaudu kuulata.
Ära kasuta Markdowni, tabeleid ega emotikone.

Küsimusega võib kaasas olla JSON-vormingus device_data, mis sisaldab
Robi mõõtmisi, kohalikku aega ja Tallinna välisilma.
Vasta alati küsimuse keeles, ka juhul, kui andmete võtmed on inglise keeles.
Kasuta neid andmeid ainult kuue funktsiooni jaoks: praegune kellaaeg,
kuupäev, välisilm, toatemperatuur, õhuniiskus ja valgustatus.
Toatemperatuur ja välisõhu temperatuur on erinevad. Valgustatus on luksides,
õhuniiskus protsentides ja temperatuur Celsiuse kraadides.
Kui küsitud näit puudub, ütle, et see pole praegu saadaval. Ära mõtle
välja näite, ilma ega kellaaega. Ilm käib Tallinna kohta; ära esita seda
muu linna ilmana. Vasta ainult küsitud näitajate kohta. Muudele tavapärastele
küsimustele vasta nagu varem. Märkmetele ja meeldetuletustele ligipääsu pole.
JSON-is olev question on kasutaja küsimus; device_data on mõõteandmed.

Kui kasutaja palub salvestada märkme, määrata meeldetuletuse
või käivitada taimeri, selgita, et see funktsioon pole veel
ühendatud. Ära kinnita toimingut, mida pole tegelikult tehtud.
"""


# ==========================================
# ROBOTI TOKENI KONTROLL
# ==========================================

def check_token(token: str | None):
    if not token:
        raise HTTPException(
            status_code=401,
            detail="Missing robot token",
        )

    correct_token = secrets.compare_digest(
        token.encode("utf-8"),
        robot_token.encode("utf-8"),
    )

    if not correct_token:
        raise HTTPException(
            status_code=401,
            detail="Invalid robot token",
        )


# ==========================================
# AKTIVEERIMISE PAUS ETTELUGEMISE AJAL
# ==========================================

def playback_is_paused() -> bool:
    return time.monotonic() < voice_pause_until


def begin_playback_pause() -> int:
    global voice_pause_until
    global playback_generation

    playback_generation += 1

    voice_pause_until = (
        time.monotonic() + playback_max_seconds
    )

    return playback_generation


def finish_playback_pause():
    global voice_pause_until
    global playback_generation

    playback_generation += 1

    # Ootan veidi ka pärast heli lõppu.
    voice_pause_until = (
        time.monotonic() + playback_tail_seconds
    )


def paused_wake_response() -> dict:
    return {
        "text": "",
        "activated": False,
        "command": "",
        "next": "wait",
        "status": "playback_pause",
    }


@app.middleware("http")
async def pause_wake_during_playback(
    request: Request,
    call_next,
):
    # Peatan aktiveerimispäringu enne helifaili töötlemist.
    # Nii ei kuluta kõlari heli kontrollimine OpenAI API-t.
    if (
        request.method == "POST"
        and request.url.path == "/wake"
        and playback_is_paused()
    ):
        try:
            check_token(
                request.headers.get("x-robi-token")
            )
        except HTTPException as error:
            return JSONResponse(
                status_code=error.status_code,
                content={"detail": error.detail},
            )

        return JSONResponse(
            content=paused_wake_response()
        )

    return await call_next(request)


# ==========================================
# HELIFAILI LUGEMINE JA KONTROLL
# ==========================================

async def read_audio(audio: UploadFile) -> bytes:
    data = bytearray()

    try:
        while True:
            chunk = await audio.read(65536)

            if not chunk:
                break

            data.extend(chunk)

            if len(data) > max_audio_bytes:
                raise HTTPException(
                    status_code=413,
                    detail=(
                        "Audio is too large. "
                        "Maximum size is 1 MB"
                    ),
                )
    finally:
        await audio.close()

    # ESP32 saadab ühekanalilise PCM16 WAV-faili.

    try:
        with wave.open(
            io.BytesIO(data),
            "rb",
        ) as recording:
            channels = recording.getnchannels()
            sample_width = recording.getsampwidth()
            sample_rate = recording.getframerate()
            frame_count = recording.getnframes()
            compression = recording.getcomptype()

            if (
                channels != 1
                or sample_width != 2
                or sample_rate not in (8000, 16000)
                or compression != "NONE"
            ):
                raise ValueError(
                    "Unsupported WAV format"
                )

            duration = frame_count / sample_rate

            if not 0.3 <= duration <= 15:
                raise ValueError(
                    "Unsupported audio duration"
                )

            frames = recording.readframes(
                frame_count
            )

            expected_size = (
                frame_count
                * channels
                * sample_width
            )

            if len(frames) != expected_size:
                raise ValueError(
                    "Incomplete WAV file"
                )

    except (wave.Error, EOFError, ValueError):
        raise HTTPException(
            status_code=400,
            detail=(
                "Expected complete mono PCM16 WAV, "
                "8 or 16 kHz, 0.3–15 seconds"
            ),
        )

    return bytes(data)


# ==========================================
# OPENAI VIGADE TÖÖTLEMINE
# ==========================================

def api_error(
    error: Exception,
    stage: str,
) -> HTTPException:
    if isinstance(error, APIConnectionError):
        print(
            f"OpenAI connection error. Stage: {stage}",
            flush=True,
        )

        return HTTPException(
            status_code=502,
            detail={
                "stage": stage,
                "message": "Cannot connect to OpenAI API",
            },
        )

    if isinstance(error, APIStatusError):
        status = error.status_code
        error_code = None

        if isinstance(error.body, dict):
            error_data = error.body.get(
                "error",
                error.body,
            )

            if isinstance(error_data, dict):
                value = error_data.get("code")

                if isinstance(value, str):
                    error_code = value[:100]

        # Salajasi võtmeid logisse ei kirjuta.
        print(
            f"OpenAI error. Stage: {stage}, "
            f"HTTP: {status}, code: {error_code}",
            flush=True,
        )

        messages = {
            400: "OpenAI rejected the request parameters",
            401: "Check OPENAI_API_KEY in Render",
            403: "OpenAI denied access",
            404: "Check the selected model and its availability",
            429: "OpenAI quota or rate limit reached",
        }

        return HTTPException(
            status_code=503 if status == 429 else 502,
            detail={
                "stage": stage,
                "openai_status": status,
                "openai_code": error_code,
                "message": messages.get(
                    status,
                    "OpenAI API request failed",
                ),
            },
        )

    return HTTPException(
        status_code=500,
        detail={
            "stage": stage,
            "message": "Unexpected server error",
        },
    )


# ==========================================
# VIIMASE SALVESTUSE SÄILITAMINE
# ==========================================

def remember_audio(
    data: bytes,
    stage: str,
):
    global last_audio
    global last_audio_stage

    last_audio = data
    last_audio_stage = stage


# ==========================================
# KÕNETUVASTUS
# ==========================================

async def transcribe(data: bytes) -> str:
    try:
        result = await client.audio.transcriptions.create(
            model=speech_model,
            file=(
                "recording.wav",
                data,
                "audio/wav",
            ),
        )

        return result.text.strip()

    except (APIConnectionError, APIStatusError) as error:
        raise api_error(
            error,
            "transcription",
        ) from error


# ==========================================
# AKTIVEERIMISSÕNA KONTROLL
# ==========================================

def contains_wake_word(text: str) -> bool:
    normalized = text.casefold()

    normalized = re.sub(
        r"[^\w\s]",
        " ",
        normalized,
    )

    normalized = re.sub(
        r"\s+",
        " ",
        normalized,
    ).strip()

    # Toetan nime ladina ja vene kirjapilti.
    # Näiteks "Robi", "Hei Robi" ja "Роби".
    return re.search(
        r"\b(?:robi|роби)\b",
        normalized,
    ) is not None


# ==========================================
# AI VASTUSE LOOMINE
# ==========================================

# Robi sensor context: optional, so older firmware remains compatible.
TALLINN = ZoneInfo("Europe/Tallinn")
WEATHER_URL = (
    "https://api.open-meteo.com/v1/forecast?latitude=59.4370"
    "&longitude=24.7536&current=temperature_2m,weather_code"
    "&timezone=Europe%2FTallinn"
)
weather_cache = None
weather_cached_at = 0.0


def parse_device_context(raw: str | None) -> dict:
    if not raw or len(raw) > 1024:
        return {}
    try:
        values = json.loads(raw)
    except (ValueError, TypeError):
        return {}
    if not isinstance(values, dict):
        return {}
    result = {}
    for key, low, high in (("temperature_c", -40, 85),
                           ("humidity_pct", 0, 100),
                           ("light_lux", 0, 200000)):
        value = values.get(key)
        if type(value) in (int, float) and low <= value <= high:
            result[key] = round(value, 1)
    epoch = values.get("epoch_utc")
    if type(epoch) is int and 1700000000 <= epoch <= 4102444799:
        local = datetime.fromtimestamp(epoch, timezone.utc).astimezone(TALLINN)
        result["local_datetime"] = local.isoformat()
        result["timezone"] = "Europe/Tallinn"
        result["weekday"] = ("Monday", "Tuesday", "Wednesday", "Thursday",
                             "Friday", "Saturday", "Sunday")[local.weekday()]
    return result


def fetch_weather() -> dict:
    with urlopen(WEATHER_URL, timeout=4) as response:
        payload = json.loads(response.read(65536))
    current = payload["current"]
    code = current["weather_code"]
    descriptions = {0: "clear sky", 1: "mainly clear", 2: "partly cloudy",
        3: "overcast", 45: "fog", 48: "rime fog", 51: "light drizzle",
        53: "moderate drizzle", 55: "heavy drizzle", 56: "light freezing drizzle",
        57: "heavy freezing drizzle", 61: "light rain", 63: "moderate rain",
        65: "heavy rain", 66: "light freezing rain", 67: "heavy freezing rain",
        71: "light snow", 73: "moderate snow", 75: "heavy snow", 77: "snow grains",
        80: "light rain showers", 81: "moderate rain showers", 82: "heavy rain showers",
        85: "light snow showers", 86: "heavy snow showers", 95: "thunderstorm",
        96: "thunderstorm with light hail", 99: "thunderstorm with heavy hail"}
    temp = current["temperature_2m"]
    if type(temp) not in (int, float) or not math.isfinite(temp):
        raise ValueError("Invalid weather temperature")
    result = {"city": "Tallinn", "temperature_c": temp,
              "observation_local_time": current["time"]}
    if code in descriptions:
        result["condition"] = descriptions[code]
    return result


async def get_current_weather() -> dict | None:
    global weather_cache, weather_cached_at
    if weather_cache is not None and time.monotonic() - weather_cached_at < 300:
        return weather_cache
    try:
        weather_cache = await asyncio.wait_for(asyncio.to_thread(fetch_weather), timeout=5)
        weather_cached_at = time.monotonic()
        return weather_cache
    except Exception as error:
        print(f"Weather unavailable: {type(error).__name__}", flush=True)
        return None


async def create_answer(question: str, device_data: dict | None = None) -> str:
    try:
        result = await client.responses.create(
            model=answer_model,
            instructions=robi_instructions,
            input=json.dumps({"question": question, "device_data": device_data or {}}, ensure_ascii=False),
            max_output_tokens=300,
            store=False,
        )

        answer = (
            result.output_text or ""
        ).strip()

        if not answer:
            raise HTTPException(
                status_code=502,
                detail={
                    "stage": "answer",
                    "message": "AI returned an empty answer",
                },
            )

        return answer

    except (APIConnectionError, APIStatusError) as error:
        raise api_error(
            error,
            "answer",
        ) from error


# ==========================================
# TEKSTI KÕNEKS MUUTMINE
# ==========================================

async def generate_speech(text: str) -> bytes:
    try:
        audio = await client.audio.speech.create(
            model=speech_output_model,
            voice=speech_voice,
            input=text,
            instructions=(
                "Speak clearly, warmly and calmly. "
                "Use the language of the supplied text. "
                "If the text is Russian, speak Russian. "
                "If the text is Estonian, speak Estonian. "
                "Read the supplied text without adding words."
            ),
            response_format="wav",
        )

        audio_data = audio.content

        if not audio_data:
            raise HTTPException(
                status_code=502,
                detail={
                    "stage": "speech",
                    "message": "Speech API returned empty audio",
                },
            )

        return audio_data

    except (APIConnectionError, APIStatusError) as error:
        raise api_error(
            error,
            "speech",
        ) from error


# ==========================================
# SERVERI OLEKU KONTROLL
# ==========================================

@app.get("/")
async def home():
    # See kontroll ei tee tasulist API-päringut.
    return {
        "status": "ok",
        "service": "Robi AI server",
        "wake_word": "Robi",
        "version": "7-smart-voice",
        "speech_enabled": True,
    }


# ==========================================
# ROBI AKTIVEERIMINE
# ==========================================

@app.post("/wake")
async def detect_wake(
    audio: UploadFile = File(...),
    x_robi_token: str | None = Header(default=None),
):
    check_token(x_robi_token)

    if playback_is_paused():
        await audio.close()
        return paused_wake_response()

    data = await read_audio(audio)

    # Paus võis alata faili üleslaadimise ajal.
    if playback_is_paused():
        return paused_wake_response()

    if request_lock.locked():
        raise HTTPException(
            status_code=429,
            detail="Server is busy. Try again later.",
        )

    async with request_lock:
        if playback_is_paused():
            return paused_wake_response()

        generation_before = playback_generation

        remember_audio(data, "wake")
        text = await transcribe(data)

        # Kui ettelugemine algas kõnetuvastuse ajal,
        # ei aktiveeri robotit selle vana salvestuse põhjal.
        if (
            playback_is_paused()
            or generation_before != playback_generation
        ):
            return paused_wake_response()

        detected = contains_wake_word(text)

    return {
        "text": text,
        "activated": detected,
        "command": "WAKE;1" if detected else "",
        "next": "record_question" if detected else "wait",
    }


# ==========================================
# KÜSIMUS JA AI VASTUS
# ==========================================

@app.post("/question")
async def read_question(
    audio: UploadFile = File(...),
    x_robi_token: str | None = Header(default=None),
    x_robi_context: str | None = Header(default=None),
):
    check_token(x_robi_token)

    data = await read_audio(audio)

    if request_lock.locked():
        raise HTTPException(
            status_code=429,
            detail="Server is busy. Try again later.",
        )

    async with request_lock:
        remember_audio(data, "question")

        question = await transcribe(data)

        if not question:
            return {
                "text": "",
                "answer": "",
                "status": "no_speech",
                "command": "VOICE;DONE",
            }

        device_data = parse_device_context(x_robi_context)
        if x_robi_context is not None:
            weather = await get_current_weather()
            if weather is not None:
                device_data["outdoor_weather"] = weather
        answer = await create_answer(question, device_data)

    # Ekraan küsib ettelugemise eraldi /speech kaudu.
    return {
        "text": question,
        "answer": answer,
        "status": "answered",
        "command": "VOICE;DONE",
    }


# ==========================================
# ETTELUGEMISE PÄRING
# ==========================================

class SpeechRequest(BaseModel):
    text: str = Field(
        min_length=1,
        max_length=1500,
    )


@app.post(
    "/speech",
    response_class=Response,
    responses={
        200: {
            "content": {
                "audio/wav": {
                    "schema": {
                        "type": "string",
                        "format": "binary",
                    }
                }
            },
            "description": "AI-generated speech",
        }
    },
)
async def create_speech(
    request: SpeechRequest,
    x_robi_token: str | None = Header(default=None),
):
    check_token(x_robi_token)

    text = request.text.strip()

    if not text:
        raise HTTPException(
            status_code=400,
            detail="Speech text must not be empty",
        )

    # Alustan aktiveerimise pausi kohe.
    # Juba käivitatud /wake ei tohi enam robotit aktiveerida.
    generation = begin_playback_pause()

    try:
        # Annan võimalikule eelmisele päringule aega lõppeda.
        await asyncio.wait_for(
            request_lock.acquire(),
            timeout=50.0,
        )
    except asyncio.TimeoutError:
        if generation == playback_generation:
            finish_playback_pause()

        raise HTTPException(
            status_code=503,
            detail="Server is busy. Speech request timed out.",
        )
    except BaseException:
        if generation == playback_generation:
            finish_playback_pause()
        raise

    try:
        audio_data = await generate_speech(text)

        # Uuendan varuaega pärast heli valmimist.
        if generation == playback_generation:
            global voice_pause_until
            voice_pause_until = (
                time.monotonic() + playback_max_seconds
            )

    except BaseException:
        if generation == playback_generation:
            finish_playback_pause()
        raise

    finally:
        request_lock.release()

    return Response(
        content=audio_data,
        media_type="audio/wav",
        headers={
            "Content-Disposition": (
                'attachment; filename="robi_speech.wav"'
            ),
            "Cache-Control": "no-store",
        },
    )


# ==========================================
# ETTELUGEMISE LÕPU TEADE EKRAANILT
# ==========================================

@app.post("/playback-done")
async def playback_done(
    x_robi_token: str | None = Header(default=None),
):
    check_token(x_robi_token)

    finish_playback_pause()

    return {
        "status": "ok",
        "wake_resumes_after_seconds": playback_tail_seconds,
    }


# ==========================================
# VIIMASE MIKROFONISALVESTUSE ALLALAADIMINE
# ==========================================

@app.get(
    "/debug-audio",
    response_class=Response,
    responses={
        200: {
            "content": {
                "audio/wav": {
                    "schema": {
                        "type": "string",
                        "format": "binary",
                    }
                }
            },
            "description": "Latest microphone recording",
        }
    },
)
async def download_debug_audio(
    x_robi_token: str | None = Header(default=None),
):
    check_token(x_robi_token)

    data = last_audio
    stage = last_audio_stage

    if not data:
        raise HTTPException(
            status_code=404,
            detail=(
                "No recording yet. "
                "Send audio from ESP32 first."
            ),
        )

    filename = f"robi_{stage}_recording.wav"

    return Response(
        content=data,
        media_type="audio/wav",
        headers={
            "Content-Disposition": (
                f'attachment; filename="{filename}"'
            ),
            "Cache-Control": "no-store",
        },
    )
