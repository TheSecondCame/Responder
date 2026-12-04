document.addEventListener('DOMContentLoaded', function () {
    const notyf = new Notyf({
        duration: 2000,
        position: {
            x: 'center',
            y: 'bottom',
        }
    });

    const maxTeams = 4;
    const addTeamBtn = document.getElementById('addTeamBtn');
    const teamContainer = document.getElementById('teamContainer');
    const newComForm = document.getElementById('newComForm');
    if (!newComForm || !addTeamBtn || !teamContainer) return;

    let teamCount = parseInt(newComForm.getAttribute('data-initial-team-count') || '0', 10) || 0;

    function renumberTeamRows() {
        const rows = Array.from(teamContainer.querySelectorAll('tr'));
        teamCount = rows.length;
        newComForm.setAttribute('data-initial-team-count', String(teamCount));
        rows.forEach((row, idx) => {
            const num = idx + 1;
            const b = row.querySelector('td b');
            if (b) b.textContent = String(num);
            const input = row.querySelector('input[type="text"]');
            if (input) {
                input.name = `teamName${num}`;
                input.placeholder = `请输入第 ${num} 个队伍名称`;
            }
            const kbd = row.querySelector('kbd');
            if (kbd) kbd.textContent = String.fromCharCode(65 + idx);
            const removeBtn = row.querySelector('.remove-team-btn');
            if (removeBtn) removeBtn.setAttribute('aria-label', `删除队伍 ${num}`);
        });
    }

    function createRemoveCell() {
        const td = document.createElement('td');
        td.className = 'text-end';
        const btn = document.createElement('button');
        btn.type = 'button';
        btn.className = 'btn btn-outline-danger btn-sm remove-team-btn';
        btn.setAttribute('aria-label', '删除该队伍');
        btn.innerHTML = '<i class="bi bi-trash"></i>';
        td.appendChild(btn);
        return td;
    }

    teamContainer.addEventListener('click', function (event) {
        const removeBtn = event.target && typeof event.target.closest === 'function'
            ? event.target.closest('.remove-team-btn')
            : null;
        if (!removeBtn) return;
        const row = removeBtn.closest('tr');
        if (row && row.parentNode === teamContainer) {
            teamContainer.removeChild(row);
            renumberTeamRows();
        }
    });

    addTeamBtn.addEventListener('click', function () {
        if (teamCount < maxTeams) {
            teamCount++;

            const newRow = document.createElement('tr');
            const newCell = document.createElement('td');
            const teamInput = document.createElement('input');
            teamInput.type = 'text';
            teamInput.name = `teamName${teamCount}`;
            teamInput.classList.add('form-control', 'form-control-sm');
            teamInput.placeholder = `请输入第 ${teamCount} 个队伍名称`;
            teamInput.autocomplete = 'off';
            teamInput.required = true;

            const newCell0 = document.createElement('td');
            const b = document.createElement('b');
            b.textContent = String(teamCount);
            newCell0.appendChild(b);

            const newCell2 = document.createElement('td');
            const key = 65 + teamCount - 1;
            const kbd = document.createElement('kbd');
            kbd.className = 'r-kbd';
            kbd.textContent = String.fromCharCode(key);
            newCell2.appendChild(kbd);

            newCell.appendChild(teamInput);
            newRow.appendChild(newCell0);
            newRow.appendChild(newCell);
            newRow.appendChild(newCell2);
            newRow.appendChild(createRemoveCell());
            teamContainer.appendChild(newRow);
            renumberTeamRows();
            teamInput.focus();
        } else {
            notyf.error('最多只能添加 4 个队伍');
        }
    });

    newComForm.addEventListener('submit', function (event) {
        event.preventDefault();
        newComForm.classList.remove('was-validated');

        if (newComForm.checkValidity() === false) {
            event.stopPropagation();
        }

        newComForm.classList.add('was-validated');

        if (newComForm.checkValidity() === true) {
            if (teamCount < 2) {
                event.stopPropagation();
                notyf.error('请至少添加 2 个队伍');
                return;
            }
            newComForm.submit();
        }
    });
});
