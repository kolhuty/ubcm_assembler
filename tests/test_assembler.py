import argparse
import contextlib
import importlib.util
import io
import os
import subprocess
import tempfile
from pathlib import Path


def parse_arguments():
    parser = argparse.ArgumentParser(
        description="test the assembler against the ubcm2.0 implementation"
    )
    parser.add_argument("assembler", type=Path)
    parser.add_argument(
        "--vm-repo", type=Path, default=os.environ.get("UBCM_VM_DIR"),
        help="path to ubcm2.0 (or set UBCM_VM_DIR)",
    )
    parser.add_argument(
        "--vm-runner", type=Path, required=True,
        help="compiled ubcm2.0 integration test runner",
    )
    return parser.parse_args()


def load_vm_generator(vm_repo: Path):
    generator_path = vm_repo / "tests" / "generate_integration.py"
    if not generator_path.is_file():
        raise RuntimeError(f"VM generator not found: {generator_path}")
    specification = importlib.util.spec_from_file_location(
        "ubcm_generate_integration", generator_path
    )
    module = importlib.util.module_from_spec(specification)
    specification.loader.exec_module(module)
    return module


def generate_vm_fixtures(generator, destination: Path):
    generator.OUTPUT_DIR = destination
    # генератор печатает статистику, которая в обычном запуске тестов не нужна
    with contextlib.redirect_stdout(io.StringIO()):
        generator.main()


def run_process(arguments):
    return subprocess.run(
        [str(argument) for argument in arguments],
        text=True, encoding="utf-8", errors="replace", capture_output=True,
    )


def assemble(assembler: Path, source: str, directory: Path, name: str):
    asm_path = directory / f"{name}.asm"
    ubc_path = directory / f"{name}.ubc"
    asm_path.write_text(source, encoding="utf-8")
    result = run_process([assembler, "-o", ubc_path, asm_path])
    assert result.returncode == 0, (
        f"assembler failed for {name}\nstdout:\n{result.stdout}\nstderr:\n{result.stderr}"
    )
    return ubc_path


def check_vm_case(assembler: Path, vm_runner: Path, fixtures: Path,
                  work: Path, name: str, source: str):
    actual = assemble(assembler, source, work, name)
    expected = fixtures / f"{name}.ubc"
    network = fixtures / f"{name}.rn"

    actual_bytes = actual.read_bytes()
    expected_bytes = expected.read_bytes()
    assert actual_bytes == expected_bytes, (
        f"{name}: output differs from the VM generator\n"
        f"actual:   {actual_bytes.hex()}\nexpected: {expected_bytes.hex()}"
    )

    result = run_process([vm_runner, name, actual, network])
    assert result.returncode == 0, (
        f"{name}: VM runner failed\nstdout:\n{result.stdout}\nstderr:\n{result.stderr}"
    )
    assert f"Integration test passed: {name}" in result.stdout, result.stdout


def check_error(assembler: Path, work: Path, source: str, expected_text: str):
    asm_path = work / "invalid.asm"
    ubc_path = work / "invalid.ubc"
    asm_path.write_text(source, encoding="utf-8")
    result = run_process([assembler, "-o", ubc_path, asm_path])
    assert result.returncode != 0, source
    assert expected_text in result.stderr, result.stderr


def make_cases(generator):
    depth_one = generator.integer(1)
    depth_values = depth_one + generator.integer(2)
    source_reference = generator.direct_address(20, 0)
    destination_reference = generator.direct_address(22, 13)
    value_bits = "1011010010110"
    subprocedure = generator.return_immediate(37) + "1011"

    cases = {
        "call_new_procedure_0110": """
CALL_PROC g1[subroutine]
EXIT
subroutine:
RETURN #11
EXIT
""",
        "call_new_network_0111": """
CALL_NETWORK g1[entry_value]
RETURN #17
EXIT
EXIT
entry_value:
.bits 0000000000000000000000000000000000000000000000000000000000011111
""",
        "call_new_procedure_and_network_1000": f"""
CALL_PROC g1[procedure]
CALL_BOTH g1[procedure], g2[31]
EXIT
procedure:
RETURN #17
EXIT
.bits {generator.immediate(23)}
EXIT
""",
        "resize_register_1100": """
RESIZE g20, #13
RESIZE g20, #21
RESIZE g20, #5
RESIZE g20, #0
RESIZE g21, #9
EXIT
""",
        "get_register_size_1101": """
RESIZE g20, #13
RESIZE g21, #128
GET_SIZE g20, g21[0]
GET_SIZE g22, g21[64]
EXIT
""",
        "jump_to_position_1010": """
JUMP finish
RESIZE g20, #13
finish:
EXIT
""",
        "return_result_1001": """
RETURN #42
EXIT
""",
        "copy_value_0101": """
RESIZE g20, #20
COPY #0x1696, g20[0]
COPY g20[0]:13, g20[7]
EXIT
""",
        "indirect_addressing_01": f"""
RESIZE g20, #13
RESIZE g21, #{len(source_reference)}
RESIZE g22, #26
RESIZE g23, #{len(destination_reference)}
COPY #0x1696, g20[0]
COPY #{int(source_reference, 2)}, g21[0]
COPY *g21[0]:13, g22[0]
COPY #{int(destination_reference, 2)}, g23[0]
COPY #0x1969, *g23[0]
EXIT
""",
        "foreign_addressing_11": f"""
RESIZE g20, #3
RESIZE g21, #{len(depth_values)}
RESIZE l10, #3
COPY #{int(depth_values, 2)}:{len(depth_values)}, g21[0]
CALL_PROC g1[middle]
COPY l10[0]:3, g20[0]
EXIT
middle:
RESIZE l11, #3
COPY #5:3, l11[0]
CALL_PROC g1[inner]
EXIT
inner:
COPY foreign(g21[0], l11[0]):3, foreign(g21[{len(depth_one)}], l10[0])
EXIT
""",
        "procedure_register_class_00": f"""
RESIZE g20, #{len(value_bits)}
COPY p31[value]:{len(value_bits)}, g20[0]
EXIT
value:
.bits {value_bits}
""",
        "accumulated_prefixes_compute_0000_0001": """
RESIZE g20, #3
RESIZE l10, #3
CALL_PROC g1[middle]
COPY l10[0]:3, g20[0]
EXIT
middle:
RESIZE l11, #3
RESIZE l12, #3
COPY #5, l11[0]
COPY #2:3, l12[0]
CALL_PROC g1[inner]
EXIT
inner:
READ 1
WRITE 2
COMPUTE ADD, l11[0]:3, l12[0]:3, l10[0]
EXIT
""",
        "superlocal_registers": """
RESIZE g20, #64
RESIZE s5, #3
GET_SIZE s5, g20[0]
EXIT
""",
        "write_activation_record_0001": """
CALL_PROC g1[subroutine]
RESIZE g20, #13
finish:
EXIT
subroutine:
WRITE 1
JUMP finish
EXIT
""",
        "conditional_execution_0010": """
RESIZE g20, #1
COPY #0, g20[0]
IF g20[0]
RESIZE g21, #7
IF #1
RESIZE g22, #9
EXIT
""",
        "procedure_node_type_1": f"""
RESIZE g20, #{len(subprocedure)}
COPY #{int(subprocedure, 2)}:{len(subprocedure)}, g20[0]
.bits 1110
EXIT
""",
    }

    operation_names = [
        "ADD", "SUB", "MUL", "DIV", "MOD", "POW", "BAND", "BOR",
        "EQ", "NE", "GT", "GE", "LT", "LE", "LAND", "LOR",
    ]
    lines = ["RESIZE g20, #81"]
    offset = 0
    for name in operation_names[:8]:
        lines.append(f"COMPUTE {name}, #13:8, #3:8, g20[{offset}]")
        offset += 8
    for name in operation_names[8:]:
        lines.append(f"COMPUTE {name}, #13:8, #3:8, g20[{offset}]")
        offset += 1
    lines.append(f"COMPUTE LNOT, #0:8, g20[{offset}]")
    offset += 1
    lines.append(f"COMPUTE BNOT, #13:8, g20[{offset}]")
    lines.append("EXIT")
    cases["integer_compute_0100"] = "\n".join(lines) + "\n"
    return cases


def main():
    arguments = parse_arguments()
    if arguments.vm_repo is None:
        raise SystemExit("--vm-repo is required (or set UBCM_VM_DIR)")

    assembler = arguments.assembler.resolve()
    vm_repo = arguments.vm_repo.resolve()
    vm_runner = arguments.vm_runner.resolve()
    if not assembler.is_file():
        raise SystemExit(f"assembler not found: {assembler}")
    if not vm_runner.is_file():
        raise SystemExit(f"VM integration runner not found: {vm_runner}")

    generator = load_vm_generator(vm_repo)
    cases = make_cases(generator)

    with tempfile.TemporaryDirectory(prefix="ubcm-assembler-tests-") as temporary:
        root = Path(temporary)
        fixtures = root / "vm-fixtures"
        assembled = root / "assembled"
        fixtures.mkdir()
        assembled.mkdir()
        generate_vm_fixtures(generator, fixtures)

        for name, source in cases.items():
            check_vm_case(assembler, vm_runner, fixtures, assembled, name, source)

        check_error(assembler, assembled, "COPY #1, #2\n", "immediate")
        check_error(assembler, assembled, "COPY #256:8, g0[0]\n", "does not fit")
        check_error(assembler, assembled, "JUMP missing\n", "unknown label")
        check_error(assembler, assembled, "SELECT 2\n", "only 0 or 1")
        check_error(assembler, assembled, "RESIZE g32, #1\n", "between 0 and 31")

    print(f"assembler tests passed: {len(cases)} VM integration cases")


if __name__ == "__main__":
    main()
